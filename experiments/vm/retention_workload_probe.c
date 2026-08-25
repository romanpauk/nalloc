#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

#include "experiments/vm/discard_model.h"
#include "nalloc/internal/allocation_statistics.h"

#define NALLOC_PROBE_RUN_COUNT ((size_t)UINT8_C(8))
#define NALLOC_PROBE_RUN_PAGES ((uint16_t)UINT8_C(64))
#define NALLOC_PROBE_SURVIVOR_INDEX ((size_t)UINT8_C(4))
#define NALLOC_PROBE_DELAY_MAX_MS UINT32_C(60000)

typedef struct {
  const nalloc_vm_backend *backend;
  nalloc_geometry_layout layout;
  nalloc_node_pool node_pool;
  nalloc_large_pool large_pool;
  nalloc_slab_density_policy density[NALLOC_SIZE_CLASS_COUNT];
  nalloc_small_runtime small;
  nalloc_medium_runtime medium;
  nalloc_large_runtime large;
  nalloc_allocation_runtime allocation;
  nalloc_small_thread thread;
} nalloc_probe_runtime;

typedef struct {
  uint64_t allocation_ns;
  uint64_t touch_ns;
  nalloc_fault_count allocation_faults;
  nalloc_fault_count touch_faults;
  size_t touched_pages;
} nalloc_probe_operation;

typedef struct {
  size_t run_count;
  size_t run_bytes;
  uint8_t pattern;
} nalloc_probe_allocation;

typedef struct {
  uint32_t sample;
  uint32_t cycle;
} nalloc_probe_point;

typedef struct {
  uint32_t cycles;
  uint32_t reuse_delay_ms;
  uint32_t collapse_delay_ms;
  uint32_t retained_chunks;
} nalloc_probe_profile;

typedef struct {
  nalloc_retention_policy policy;
  uint16_t expected_pages;
  uint8_t expected_runs;
  nalloc_retention_outcome expected_outcome;
} nalloc_probe_reclamation;

static uint64_t nalloc_probe_monotonic_nanoseconds(void) {
#if defined(_WIN32)
  LARGE_INTEGER counter;
  LARGE_INTEGER frequency;
  if (QueryPerformanceCounter(&counter) == 0 ||
      QueryPerformanceFrequency(&frequency) == 0 || frequency.QuadPart == 0) {
    return 0U;
  }
  return (uint64_t)((long double)counter.QuadPart * 1000000000.0L /
                    (long double)frequency.QuadPart);
#else
  struct timespec value;
  if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) {
    return 0U;
  }
  return (uint64_t)value.tv_sec * UINT64_C(1000000000) +
         (uint64_t)value.tv_nsec;
#endif
}

static bool nalloc_probe_parse_positive(const char *text, uint32_t *value) {
  errno = 0;
  char *end = NULL;
  const uintmax_t parsed = strtoumax(text, &end, 10);
  if (value == NULL || errno != 0 || end == text || *end != '\0' ||
      parsed == 0U || parsed > UINT32_C(100)) {
    return false;
  }
  *value = (uint32_t)parsed;
  return true;
}

static bool nalloc_probe_parse_delay(const char *text, uint32_t *value) {
  errno = 0;
  char *end = NULL;
  const uintmax_t parsed = strtoumax(text, &end, 10);
  if (value == NULL || errno != 0 || end == text || *end != '\0' ||
      parsed > NALLOC_PROBE_DELAY_MAX_MS) {
    return false;
  }
  *value = (uint32_t)parsed;
  return true;
}

static bool nalloc_probe_wait_milliseconds(uint32_t milliseconds) {
  if (milliseconds == 0U) {
    return true;
  }
#if defined(_WIN32)
  Sleep((DWORD)milliseconds);
  return true;
#else
  struct timespec request = {(time_t)(milliseconds / UINT32_C(1000)),
                             (long)(milliseconds % UINT32_C(1000)) * 1000000L};
  struct timespec remaining = {0};
  while (nanosleep(&request, &remaining) != 0) {
    if (errno != EINTR) {
      return false;
    }
    request = remaining;
  }
  return true;
#endif
}

static bool nalloc_probe_runtime_initialize(nalloc_probe_runtime *runtime) {
  if (runtime == NULL) {
    return false;
  }
  *runtime = (nalloc_probe_runtime){0};
  runtime->backend = nalloc_vm_platform_backend();
  if (runtime->backend == NULL ||
      nalloc_geometry_layout_bootstrap(runtime->backend, NALLOC_GEOMETRY_G1,
                                       &runtime->layout) != NALLOC_VM_OK ||
      nalloc_node_pool_bootstrap(runtime->backend, &runtime->layout,
                                 (nalloc_node_pool_config){0U, 1U, 0U, 2U},
                                 &runtime->node_pool)
              .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY ||
      nalloc_large_pool_bootstrap(runtime->backend, &runtime->layout,
                                  &runtime->large_pool)
              .outcome != NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
    return false;
  }
  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_size_class_record *const record =
        nalloc_size_class_record_for(nalloc_class_id_make(value));
    const uint16_t slots = nalloc_size_class_slot_count(record);
    runtime->density[value] = (nalloc_slab_density_policy){
        (uint16_t)((slots * UINT16_C(3) + UINT16_C(3)) / UINT16_C(4)), false,
        0U};
  }
  runtime->small = (nalloc_small_runtime){&runtime->layout,
                                          &runtime->node_pool,
                                          runtime->backend,
                                          runtime->density,
                                          1U,
                                          0U};
  runtime->medium = (nalloc_medium_runtime){
      &runtime->layout, &runtime->node_pool, runtime->backend, 1U, 0U};
  runtime->large = (nalloc_large_runtime){
      &runtime->layout, &runtime->large_pool, runtime->backend};
  runtime->allocation = (nalloc_allocation_runtime){
      &runtime->small, &runtime->medium, &runtime->large,
      nalloc_allocation_policy_default()};
  return nalloc_small_thread_initialize(&runtime->thread) &&
         nalloc_small_thread_register(&runtime->small, 0U, &runtime->thread)
                 .outcome == NALLOC_SMALL_OK &&
         nalloc_allocation_runtime_is_canonical(&runtime->allocation);
}

static bool nalloc_probe_runtime_destroy(nalloc_probe_runtime *runtime) {
  if (runtime == NULL) {
    return false;
  }
  bool success = true;
  if (runtime->thread.state == NALLOC_SMALL_THREAD_REGISTERED) {
    success =
        nalloc_medium_drain_returned(&runtime->medium, &runtime->thread.domain)
                .outcome == NALLOC_MEDIUM_OK &&
        success;
    success =
        nalloc_small_thread_close(&runtime->small, &runtime->thread).outcome ==
            NALLOC_SMALL_OK &&
        success;
  }
  if (nalloc_large_pool_has_reservation(&runtime->large_pool)) {
    success = nalloc_large_pool_release(runtime->backend,
                                        &runtime->large_pool) == NALLOC_VM_OK &&
              success;
  }
  if (nalloc_node_pool_has_reservation(&runtime->node_pool)) {
    success = nalloc_node_pool_release(runtime->backend, &runtime->node_pool) ==
                  NALLOC_VM_OK &&
              success;
  }
  if (nalloc_geometry_layout_has_reservations(&runtime->layout)) {
    success = nalloc_geometry_layout_release(
                  runtime->backend, &runtime->layout) == NALLOC_VM_OK &&
              success;
  }
  return success;
}

static nalloc_discard_region
nalloc_probe_payload_view(uintptr_t address, size_t bytes, size_t page_size) {
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_discard_region view = {
      (void *)address, bytes, page_size, NULL, 0U, false};
  // NOLINTEND(performance-no-int-to-ptr)
  return view;
}

static bool nalloc_probe_observe_stage(nalloc_probe_runtime *runtime,
                                       const char *scenario,
                                       nalloc_probe_point point,
                                       const char *stage, uintptr_t address,
                                       size_t bytes) {
  nalloc_allocation_owner_statistics statistics = {0};
  nalloc_mapping_observation mapping = {0};
  const nalloc_discard_region view =
      nalloc_probe_payload_view(address, bytes, runtime->layout.page_size);
  if (!nalloc_allocation_owner_statistics_snapshot_checked(
          &runtime->allocation, &runtime->thread.domain, &statistics) ||
      !nalloc_discard_region_observe(&view, &mapping)) {
    return false;
  }
  printf("stage,scenario=%s,sample=%" PRIu32 ",cycle=%" PRIu32
         ",name=%s,chunks=%" PRIu64 ",available_pages=%" PRIu64
         ",retained_pages=%" PRIu64 ",committed_pages=%" PRIu64
         ",live_runs=%" PRIu64 ",live_usable_bytes=%" PRIu64
         ",resident_pages=%zu,rss_bytes=%" PRIu64
         ",anonymous_huge_bytes=%" PRIu64 ",rss_available=%u\n",
         scenario, point.sample, point.cycle, stage, statistics.chunk_count,
         statistics.ordinary_available_pages,
         statistics.ordinary_retained_pages, statistics.committed_payload_pages,
         statistics.medium_live_runs, statistics.medium_live_usable_bytes,
         mapping.resident_pages, mapping.rss_bytes,
         mapping.anonymous_huge_bytes, mapping.rss_available ? 1U : 0U);
  return true;
}

static bool nalloc_probe_observe_after_delay(nalloc_probe_runtime *runtime,
                                             uint32_t delay_ms,
                                             uintptr_t address, size_t bytes,
                                             const char *scenario,
                                             nalloc_probe_point point,
                                             const char *stage) {
  return delay_ms == 0U || (nalloc_probe_wait_milliseconds(delay_ms) &&
                            nalloc_probe_observe_stage(runtime, scenario, point,
                                                       stage, address, bytes));
}

static void nalloc_probe_print_operation(const char *scenario,
                                         nalloc_probe_point point,
                                         const char *name,
                                         nalloc_probe_operation operation,
                                         bool same_addresses) {
  printf("operation,scenario=%s,sample=%" PRIu32 ",cycle=%" PRIu32
         ",name=%s,allocation_ns=%" PRIu64 ",allocation_minor=%" PRIu64
         ",allocation_major=%" PRIu64 ",touch_ns=%" PRIu64
         ",touch_minor=%" PRIu64 ",touch_major=%" PRIu64
         ",touched_pages=%zu,same_addresses=%u\n",
         scenario, point.sample, point.cycle, name, operation.allocation_ns,
         operation.allocation_faults.minor, operation.allocation_faults.major,
         operation.touch_ns, operation.touch_faults.minor,
         operation.touch_faults.major, operation.touched_pages,
         same_addresses ? 1U : 0U);
}

static bool
nalloc_probe_allocate_and_touch(nalloc_probe_runtime *runtime,
                                nalloc_probe_allocation allocation,
                                uintptr_t addresses[NALLOC_PROBE_RUN_COUNT],
                                nalloc_probe_operation *operation) {
  if (runtime == NULL || allocation.run_count == 0U ||
      allocation.run_count > NALLOC_PROBE_RUN_COUNT || addresses == NULL ||
      operation == NULL) {
    return false;
  }
  *operation = (nalloc_probe_operation){0};
  nalloc_fault_count before = {0};
  nalloc_fault_count after = {0};
  if (!nalloc_fault_count_read(&before)) {
    return false;
  }
  const uint64_t allocation_begin = nalloc_probe_monotonic_nanoseconds();
  for (size_t index = 0U; index < allocation.run_count; ++index) {
    if (nalloc_medium_allocate(&runtime->medium, &runtime->thread.domain, 0U,
                               0U, allocation.run_bytes, &addresses[index])
            .outcome != NALLOC_MEDIUM_OK) {
      return false;
    }
  }
  const uint64_t allocation_end = nalloc_probe_monotonic_nanoseconds();
  if (!nalloc_fault_count_read(&after) ||
      !nalloc_fault_count_delta(after, before, &operation->allocation_faults)) {
    return false;
  }
  operation->allocation_ns = allocation_end - allocation_begin;

  before = (nalloc_fault_count){0};
  after = (nalloc_fault_count){0};
  if (!nalloc_fault_count_read(&before)) {
    return false;
  }
  const uint64_t touch_begin = nalloc_probe_monotonic_nanoseconds();
  for (size_t index = 0U; index < allocation.run_count; ++index) {
    nalloc_discard_region view = nalloc_probe_payload_view(
        addresses[index], allocation.run_bytes, runtime->layout.page_size);
    size_t touched = 0U;
    if (!nalloc_discard_region_write_pages(&view, allocation.pattern,
                                           &touched)) {
      return false;
    }
    operation->touched_pages += touched;
  }
  const uint64_t touch_end = nalloc_probe_monotonic_nanoseconds();
  if (!nalloc_fault_count_read(&after) ||
      !nalloc_fault_count_delta(after, before, &operation->touch_faults)) {
    return false;
  }
  operation->touch_ns = touch_end - touch_begin;
  return true;
}

static bool
nalloc_probe_deallocate_runs(nalloc_probe_runtime *runtime,
                             uintptr_t addresses[NALLOC_PROBE_RUN_COUNT],
                             size_t run_count) {
  bool success = true;
  for (size_t index = 0U; index < run_count; ++index) {
    if (addresses[index] == 0U) {
      continue;
    }
    success = nalloc_medium_deallocate(
                  &runtime->medium, &runtime->thread.domain, addresses[index])
                      .outcome == NALLOC_MEDIUM_OK &&
              success;
    addresses[index] = 0U;
  }
  return success;
}

static bool nalloc_probe_same_address_set(
    const uintptr_t expected[NALLOC_PROBE_RUN_COUNT], size_t expected_count,
    const uintptr_t actual[NALLOC_PROBE_RUN_COUNT], size_t actual_count) {
  if (expected_count != actual_count) {
    return false;
  }
  uint8_t matched = 0U;
  for (size_t actual_index = 0U; actual_index < actual_count; ++actual_index) {
    bool found = false;
    for (size_t expected_index = 0U; expected_index < expected_count;
         ++expected_index) {
      const uint8_t bit = (uint8_t)(UINT8_C(1) << expected_index);
      if (actual[actual_index] == expected[expected_index] &&
          (matched & bit) == 0U) {
        matched = (uint8_t)(matched | bit);
        found = true;
        break;
      }
    }
    if (!found) {
      return false;
    }
  }
  return true;
}

static bool nalloc_probe_reclaim(nalloc_probe_runtime *runtime,
                                 const char *scenario, nalloc_probe_point point,
                                 nalloc_probe_reclamation reclamation) {
  nalloc_fault_count before = {0};
  nalloc_fault_count after = {0};
  nalloc_fault_count faults = {0};
  if (!nalloc_fault_count_read(&before)) {
    return false;
  }
  const uint64_t begin = nalloc_probe_monotonic_nanoseconds();
  const nalloc_retention_result result =
      nalloc_allocation_reclaim_owner_checked(
          &runtime->allocation, &runtime->thread, &reclamation.policy);
  const uint64_t end = nalloc_probe_monotonic_nanoseconds();
  if (!nalloc_fault_count_read(&after) ||
      !nalloc_fault_count_delta(after, before, &faults)) {
    return false;
  }
  printf("reclaim,scenario=%s,sample=%" PRIu32 ",cycle=%" PRIu32 ",ns=%" PRIu64
         ",minor=%" PRIu64 ",major=%" PRIu64
         ",outcome=%u,status=%u,observed_pages=%u,attempted_pages=%u"
         ",reclaimed_pages=%u,attempted_runs=%u,reclaimed_runs=%u\n",
         scenario, point.sample, point.cycle, end - begin, faults.minor,
         faults.major, (unsigned int)result.outcome,
         (unsigned int)result.operation_status,
         (unsigned int)result.retained_pages_observed,
         (unsigned int)result.attempted_pages,
         (unsigned int)result.reclaimed_pages,
         (unsigned int)result.attempted_runs,
         (unsigned int)result.reclaimed_runs);
  return result.outcome == reclamation.expected_outcome &&
         result.operation_status == NALLOC_VM_OK &&
         result.reclaimed_pages == reclamation.expected_pages &&
         result.reclaimed_runs == reclamation.expected_runs;
}

static bool nalloc_probe_whole_chunk(uint32_t sample,
                                     nalloc_probe_profile profile) {
  nalloc_probe_runtime runtime = {0};
  uintptr_t live[NALLOC_PROBE_RUN_COUNT] = {0};
  uintptr_t original = 0U;
  bool success = nalloc_probe_runtime_initialize(&runtime);
  if (!success) {
    fprintf(stderr, "whole-chunk runtime bootstrap failed\n");
    goto cleanup;
  }
  const size_t chunk_bytes = runtime.layout.page_size * NALLOC_CHUNK_PAGES;
  for (uint32_t cycle = 0U; cycle < profile.cycles; ++cycle) {
    const nalloc_probe_point point = {sample, cycle};
    nalloc_probe_operation initial = {0};
    success = nalloc_probe_allocate_and_touch(
        &runtime,
        (nalloc_probe_allocation){1U, chunk_bytes, NALLOC_DISCARD_PATTERN},
        live, &initial);
    const bool initial_same =
        success && (original == 0U || live[0] == original);
    if (success && original == 0U) {
      original = live[0];
    }
    nalloc_probe_print_operation("whole", point, "cycle_fill", initial,
                                 initial_same);
    if (!success || !initial_same ||
        !nalloc_probe_observe_stage(&runtime, "whole", point, "live_filled",
                                    original, chunk_bytes) ||
        !nalloc_probe_deallocate_runs(&runtime, live, 1U) ||
        !nalloc_probe_observe_stage(&runtime, "whole", point, "retained",
                                    original, chunk_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.reuse_delay_ms,
                                          original, chunk_bytes, "whole", point,
                                          "retained_delayed")) {
      success = false;
      goto cleanup;
    }

    nalloc_probe_operation retained = {0};
    success = nalloc_probe_allocate_and_touch(
        &runtime,
        (nalloc_probe_allocation){1U, chunk_bytes,
                                  NALLOC_DISCARD_RETOUCH_PATTERN},
        live, &retained);
    const bool retained_same = success && live[0] == original;
    nalloc_probe_print_operation("whole", point, "retained_reuse", retained,
                                 retained_same);
    if (!success || !retained_same ||
        !nalloc_probe_observe_stage(&runtime, "whole", point,
                                    "retained_refilled", original,
                                    chunk_bytes) ||
        !nalloc_probe_deallocate_runs(&runtime, live, 1U) ||
        !nalloc_probe_reclaim(
            &runtime, "whole", point,
            (nalloc_probe_reclamation){
                {0U, NALLOC_CHUNK_PAGES, NALLOC_CHUNK_PAGES, 1U, 0U},
                NALLOC_CHUNK_PAGES,
                1U,
                NALLOC_RETENTION_OK}) ||
        !nalloc_probe_observe_stage(&runtime, "whole", point, "reclaimed",
                                    original, chunk_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.reuse_delay_ms,
                                          original, chunk_bytes, "whole", point,
                                          "reclaimed_delayed")) {
      success = false;
      goto cleanup;
    }

    nalloc_probe_operation reclaimed = {0};
    success = nalloc_probe_allocate_and_touch(
        &runtime,
        (nalloc_probe_allocation){1U, chunk_bytes, NALLOC_DISCARD_PATTERN},
        live, &reclaimed);
    const bool reclaimed_same = success && live[0] == original;
    nalloc_probe_print_operation("whole", point, "reclaimed_reuse", reclaimed,
                                 reclaimed_same);
    if (!success || !reclaimed_same ||
        !nalloc_probe_observe_stage(&runtime, "whole", point,
                                    "reclaimed_refilled", original,
                                    chunk_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.collapse_delay_ms,
                                          original, chunk_bytes, "whole", point,
                                          "reclaimed_refilled_delayed") ||
        !nalloc_probe_deallocate_runs(&runtime, live, 1U)) {
      success = false;
      goto cleanup;
    }
  }

cleanup:
  success = nalloc_probe_deallocate_runs(&runtime, live, 1U) && success;
  return nalloc_probe_runtime_destroy(&runtime) && success;
}

static bool nalloc_probe_sparse_runs_are_canonical(
    nalloc_probe_runtime *runtime,
    const uintptr_t addresses[NALLOC_PROBE_RUN_COUNT], uintptr_t *chunk_base) {
  if (runtime == NULL || addresses == NULL || chunk_base == NULL) {
    return false;
  }
  const nalloc_page_id first = nalloc_geometry_page_id_unchecked(
      &runtime->layout.geometry, addresses[0]);
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(first);
  nalloc_page_id chunk_first = nalloc_page_id_invalid();
  if (!nalloc_geometry_chunk_first_page_checked(&runtime->layout.geometry,
                                                chunk, &chunk_first) ||
      !nalloc_geometry_page_address_checked(&runtime->layout.geometry,
                                            chunk_first, chunk_base)) {
    return false;
  }
  for (size_t index = 0U; index < NALLOC_PROBE_RUN_COUNT; ++index) {
    const nalloc_page_id page = nalloc_geometry_page_id_unchecked(
        &runtime->layout.geometry, addresses[index]);
    if (!nalloc_chunk_id_equal(nalloc_geometry_chunk_id_unchecked(page),
                               chunk) ||
        nalloc_geometry_page_in_chunk_unchecked(page).value !=
            (uint16_t)(index * NALLOC_PROBE_RUN_PAGES)) {
      return false;
    }
  }
  return true;
}

static bool nalloc_probe_sparse_chunk(uint32_t sample,
                                      nalloc_probe_profile profile) {
  nalloc_probe_runtime runtime = {0};
  uintptr_t initial[NALLOC_PROBE_RUN_COUNT] = {0};
  uintptr_t freed[NALLOC_PROBE_RUN_COUNT] = {0};
  uintptr_t refill[NALLOC_PROBE_RUN_COUNT] = {0};
  uintptr_t chunk_base = 0U;
  uintptr_t stable_chunk_base = 0U;
  bool success = nalloc_probe_runtime_initialize(&runtime);
  if (!success) {
    fprintf(stderr, "sparse runtime bootstrap failed\n");
    goto cleanup;
  }
  const size_t run_bytes =
      runtime.layout.page_size * (size_t)NALLOC_PROBE_RUN_PAGES;
  const size_t chunk_bytes = runtime.layout.page_size * NALLOC_CHUNK_PAGES;
  for (uint32_t cycle = 0U; cycle < profile.cycles; ++cycle) {
    const nalloc_probe_point point = {sample, cycle};
    nalloc_probe_operation initial_fill = {0};
    success = nalloc_probe_allocate_and_touch(
        &runtime,
        (nalloc_probe_allocation){NALLOC_PROBE_RUN_COUNT, run_bytes,
                                  NALLOC_DISCARD_PATTERN},
        initial, &initial_fill);
    const bool canonical = success && nalloc_probe_sparse_runs_are_canonical(
                                          &runtime, initial, &chunk_base);
    const bool initial_same = canonical && (stable_chunk_base == 0U ||
                                            chunk_base == stable_chunk_base);
    if (canonical && stable_chunk_base == 0U) {
      stable_chunk_base = chunk_base;
    }
    nalloc_probe_print_operation("sparse", point, "cycle_fill", initial_fill,
                                 initial_same);
    if (!success || !initial_same ||
        !nalloc_probe_observe_stage(&runtime, "sparse", point, "dense_live",
                                    chunk_base, chunk_bytes)) {
      success = false;
      goto cleanup;
    }

    size_t freed_count = 0U;
    const uintptr_t survivor = initial[NALLOC_PROBE_SURVIVOR_INDEX];
    for (size_t index = 0U; index < NALLOC_PROBE_RUN_COUNT; ++index) {
      if (index == NALLOC_PROBE_SURVIVOR_INDEX) {
        continue;
      }
      freed[freed_count] = initial[index];
      ++freed_count;
      if (nalloc_medium_deallocate(&runtime.medium, &runtime.thread.domain,
                                   initial[index])
              .outcome != NALLOC_MEDIUM_OK) {
        success = false;
        goto cleanup;
      }
      initial[index] = 0U;
    }
    if (!nalloc_probe_observe_stage(&runtime, "sparse", point,
                                    "sparse_retained", chunk_base,
                                    chunk_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.reuse_delay_ms,
                                          chunk_base, chunk_bytes, "sparse",
                                          point, "sparse_retained_delayed")) {
      success = false;
      goto cleanup;
    }

    nalloc_probe_operation retained = {0};
    success = nalloc_probe_allocate_and_touch(
        &runtime,
        (nalloc_probe_allocation){freed_count, run_bytes,
                                  NALLOC_DISCARD_RETOUCH_PATTERN},
        refill, &retained);
    const bool retained_same =
        success &&
        nalloc_probe_same_address_set(freed, freed_count, refill, freed_count);
    nalloc_probe_print_operation("sparse", point, "retained_hole_reuse",
                                 retained, retained_same);
    if (!success || !retained_same ||
        !nalloc_probe_deallocate_runs(&runtime, refill, freed_count) ||
        !nalloc_probe_reclaim(
            &runtime, "sparse", point,
            (nalloc_probe_reclamation){
                {0U, (uint16_t)(NALLOC_CHUNK_PAGES - NALLOC_PROBE_RUN_PAGES),
                 NALLOC_PROBE_RUN_PAGES, NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U},
                (uint16_t)(NALLOC_CHUNK_PAGES - NALLOC_PROBE_RUN_PAGES),
                2U,
                NALLOC_RETENTION_OK}) ||
        !nalloc_probe_observe_stage(&runtime, "sparse", point,
                                    "sparse_reclaimed", chunk_base,
                                    chunk_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.reuse_delay_ms,
                                          chunk_base, chunk_bytes, "sparse",
                                          point, "sparse_reclaimed_delayed")) {
      success = false;
      goto cleanup;
    }

    // Experiment payload validation: reclamation holes must preserve the live
    // survivor's first application byte.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    if (*(const volatile uint8_t *)survivor != NALLOC_DISCARD_PATTERN) {
      success = false;
      goto cleanup;
    }
    // NOLINTEND(performance-no-int-to-ptr)

    nalloc_probe_operation reclaimed = {0};
    success = nalloc_probe_allocate_and_touch(
        &runtime,
        (nalloc_probe_allocation){freed_count, run_bytes,
                                  NALLOC_DISCARD_PATTERN},
        refill, &reclaimed);
    const bool reclaimed_same =
        success &&
        nalloc_probe_same_address_set(freed, freed_count, refill, freed_count);
    nalloc_probe_print_operation("sparse", point, "reclaimed_hole_reuse",
                                 reclaimed, reclaimed_same);
    if (!success || !reclaimed_same ||
        !nalloc_probe_observe_stage(&runtime, "sparse", point, "dense_refilled",
                                    chunk_base, chunk_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.collapse_delay_ms,
                                          chunk_base, chunk_bytes, "sparse",
                                          point, "dense_refilled_delayed") ||
        !nalloc_probe_deallocate_runs(&runtime, refill, freed_count) ||
        !nalloc_probe_deallocate_runs(&runtime, initial,
                                      NALLOC_PROBE_RUN_COUNT)) {
      success = false;
      goto cleanup;
    }
  }

cleanup:
  success =
      nalloc_probe_deallocate_runs(&runtime, refill, NALLOC_PROBE_RUN_COUNT) &&
      success;
  success =
      nalloc_probe_deallocate_runs(&runtime, initial, NALLOC_PROBE_RUN_COUNT) &&
      success;
  return nalloc_probe_runtime_destroy(&runtime) && success;
}

static bool nalloc_probe_multichunk_range_is_canonical(
    nalloc_probe_runtime *runtime,
    const uintptr_t addresses[NALLOC_PROBE_RUN_COUNT], uintptr_t *range_base) {
  if (runtime == NULL || addresses == NULL || range_base == NULL) {
    return false;
  }
  const nalloc_page_id first = nalloc_geometry_page_id_unchecked(
      &runtime->layout.geometry, addresses[0]);
  const nalloc_chunk_id first_chunk = nalloc_geometry_chunk_id_unchecked(first);
  if (first_chunk.value >
      UINT32_MAX - (uint32_t)(NALLOC_PROBE_RUN_COUNT - 1U)) {
    return false;
  }
  for (size_t index = 0U; index < NALLOC_PROBE_RUN_COUNT; ++index) {
    const nalloc_page_id page = nalloc_geometry_page_id_unchecked(
        &runtime->layout.geometry, addresses[index]);
    const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(page);
    if (nalloc_geometry_page_in_chunk_unchecked(page).value != 0U ||
        chunk.value != first_chunk.value + (uint32_t)index) {
      return false;
    }
  }
  *range_base = addresses[0];
  return true;
}

static bool nalloc_probe_retained_ceiling(uint32_t sample,
                                          nalloc_probe_profile profile) {
  nalloc_probe_runtime runtime = {0};
  uintptr_t live[NALLOC_PROBE_RUN_COUNT] = {0};
  uintptr_t expected[NALLOC_PROBE_RUN_COUNT] = {0};
  uintptr_t range_base = 0U;
  bool success = nalloc_probe_runtime_initialize(&runtime);
  if (!success) {
    fprintf(stderr, "retained-ceiling runtime bootstrap failed\n");
    goto cleanup;
  }
  const size_t chunk_bytes = runtime.layout.page_size * NALLOC_CHUNK_PAGES;
  const size_t range_bytes = chunk_bytes * NALLOC_PROBE_RUN_COUNT;
  const uint16_t retained_pages =
      (uint16_t)(profile.retained_chunks * NALLOC_CHUNK_PAGES);
  const uint16_t reclaimed_pages =
      (uint16_t)(NALLOC_RETENTION_OWNER_PAGE_CAPACITY - retained_pages);
  const uint8_t reclaimed_runs =
      (uint8_t)(NALLOC_PROBE_RUN_COUNT - profile.retained_chunks);
  const uint16_t page_budget =
      reclaimed_pages == 0U ? NALLOC_CHUNK_PAGES : reclaimed_pages;
  const nalloc_retention_outcome expected_outcome =
      reclaimed_pages == 0U ? NALLOC_RETENTION_NO_WORK : NALLOC_RETENTION_OK;

  for (uint32_t cycle = 0U; cycle < profile.cycles; ++cycle) {
    const nalloc_probe_point point = {sample, cycle};
    nalloc_probe_operation initial = {0};
    success = nalloc_probe_allocate_and_touch(
        &runtime,
        (nalloc_probe_allocation){NALLOC_PROBE_RUN_COUNT, chunk_bytes,
                                  NALLOC_DISCARD_PATTERN},
        live, &initial);
    const bool canonical =
        success &&
        nalloc_probe_multichunk_range_is_canonical(&runtime, live, &range_base);
    bool initial_same = canonical;
    if (canonical && expected[0] == 0U) {
      memcpy(expected, live, sizeof(expected));
    } else if (canonical) {
      initial_same = nalloc_probe_same_address_set(
          expected, NALLOC_PROBE_RUN_COUNT, live, NALLOC_PROBE_RUN_COUNT);
    }
    nalloc_probe_print_operation("ceiling", point, "cycle_fill", initial,
                                 initial_same);
    if (!success || !initial_same ||
        !nalloc_probe_observe_stage(&runtime, "ceiling", point, "dense_live",
                                    range_base, range_bytes) ||
        !nalloc_probe_deallocate_runs(&runtime, live, NALLOC_PROBE_RUN_COUNT) ||
        !nalloc_probe_observe_stage(&runtime, "ceiling", point, "retained",
                                    range_base, range_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.reuse_delay_ms,
                                          range_base, range_bytes, "ceiling",
                                          point, "retained_delayed") ||
        !nalloc_probe_reclaim(
            &runtime, "ceiling", point,
            (nalloc_probe_reclamation){{retained_pages, page_budget,
                                        NALLOC_CHUNK_PAGES,
                                        NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U},
                                       reclaimed_pages,
                                       reclaimed_runs,
                                       expected_outcome}) ||
        !nalloc_probe_observe_stage(&runtime, "ceiling", point,
                                    "ceiling_reclaimed", range_base,
                                    range_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.reuse_delay_ms,
                                          range_base, range_bytes, "ceiling",
                                          point, "ceiling_reclaimed_delayed")) {
      success = false;
      goto cleanup;
    }

    nalloc_probe_operation refill = {0};
    success = nalloc_probe_allocate_and_touch(
        &runtime,
        (nalloc_probe_allocation){NALLOC_PROBE_RUN_COUNT, chunk_bytes,
                                  NALLOC_DISCARD_RETOUCH_PATTERN},
        live, &refill);
    const bool refill_same = success && nalloc_probe_same_address_set(
                                            expected, NALLOC_PROBE_RUN_COUNT,
                                            live, NALLOC_PROBE_RUN_COUNT);
    nalloc_probe_print_operation("ceiling", point, "ceiling_refill", refill,
                                 refill_same);
    if (!success || !refill_same ||
        !nalloc_probe_observe_stage(&runtime, "ceiling", point,
                                    "dense_refilled", range_base,
                                    range_bytes) ||
        !nalloc_probe_observe_after_delay(&runtime, profile.collapse_delay_ms,
                                          range_base, range_bytes, "ceiling",
                                          point, "dense_refilled_delayed") ||
        !nalloc_probe_deallocate_runs(&runtime, live, NALLOC_PROBE_RUN_COUNT)) {
      success = false;
      goto cleanup;
    }
  }

cleanup:
  success =
      nalloc_probe_deallocate_runs(&runtime, live, NALLOC_PROBE_RUN_COUNT) &&
      success;
  return nalloc_probe_runtime_destroy(&runtime) && success;
}

int main(int argument_count, char **arguments) {
  uint32_t iterations = 1U;
  nalloc_probe_profile profile = {1U, 0U, 0U, 4U};
  bool run_whole = true;
  bool run_sparse = true;
  bool run_ceiling = true;
  for (int index = 1; index < argument_count; ++index) {
    if (strncmp(arguments[index], "--iterations=", 13U) == 0) {
      if (!nalloc_probe_parse_positive(arguments[index] + 13U, &iterations)) {
        return 2;
      }
    } else if (strncmp(arguments[index], "--cycles=", 9U) == 0) {
      if (!nalloc_probe_parse_positive(arguments[index] + 9U,
                                       &profile.cycles)) {
        return 2;
      }
    } else if (strncmp(arguments[index], "--reuse-delay-ms=", 17U) == 0) {
      if (!nalloc_probe_parse_delay(arguments[index] + 17U,
                                    &profile.reuse_delay_ms)) {
        return 2;
      }
    } else if (strncmp(arguments[index], "--collapse-delay-ms=", 20U) == 0) {
      if (!nalloc_probe_parse_delay(arguments[index] + 20U,
                                    &profile.collapse_delay_ms)) {
        return 2;
      }
    } else if (strncmp(arguments[index], "--retained-chunks=", 18U) == 0) {
      uint32_t retained_chunks = 0U;
      if (!nalloc_probe_parse_delay(arguments[index] + 18U, &retained_chunks) ||
          retained_chunks > NALLOC_PAGE_ARENA_CHUNK_CAPACITY) {
        return 2;
      }
      profile.retained_chunks = retained_chunks;
    } else if (strncmp(arguments[index], "--scenario=", 11U) == 0) {
      const char *const scenario = arguments[index] + 11U;
      run_whole =
          strcmp(scenario, "whole") == 0 || strcmp(scenario, "all") == 0;
      run_sparse =
          strcmp(scenario, "sparse") == 0 || strcmp(scenario, "all") == 0;
      run_ceiling =
          strcmp(scenario, "ceiling") == 0 || strcmp(scenario, "all") == 0;
      if (!run_whole && !run_sparse && !run_ceiling) {
        return 2;
      }
    } else {
      fprintf(stderr,
              "usage: %s [--iterations=N] "
              "[--cycles=N] [--reuse-delay-ms=N] "
              "[--collapse-delay-ms=N] "
              "[--retained-chunks=0..8] "
              "[--scenario=whole|sparse|ceiling|all]\n",
              arguments[0]);
      return 2;
    }
  }
  if (iterations > UINT32_C(100) / profile.cycles) {
    fprintf(stderr, "iterations multiplied by cycles must not exceed 100\n");
    return 2;
  }

  const nalloc_vm_backend *const backend = nalloc_vm_platform_backend();
  nalloc_vm_info information = {0};
  if (backend == NULL ||
      nalloc_vm_query(backend, &information) != NALLOC_VM_OK) {
    return 1;
  }
  printf("configuration,page_size=%zu,huge_page_size=%zu,capabilities=%" PRIu32
         ",iterations=%" PRIu32 ",cycles=%" PRIu32 ",reuse_delay_ms=%" PRIu32
         ",collapse_delay_ms=%" PRIu32 ",retained_chunks=%" PRIu32
         ",whole=%u,sparse=%u,ceiling=%u\n",
         information.page_size, information.huge_page_size,
         information.capabilities, iterations, profile.cycles,
         profile.reuse_delay_ms, profile.collapse_delay_ms,
         profile.retained_chunks, run_whole ? 1U : 0U, run_sparse ? 1U : 0U,
         run_ceiling ? 1U : 0U);
  for (uint32_t sample = 0U; sample < iterations; ++sample) {
    if ((run_whole && !nalloc_probe_whole_chunk(sample, profile)) ||
        (run_sparse && !nalloc_probe_sparse_chunk(sample, profile)) ||
        (run_ceiling && !nalloc_probe_retained_ceiling(sample, profile))) {
      return 1;
    }
  }
  return 0;
}
