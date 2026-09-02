#include "nalloc/internal/allocation_runtime.h"

#include <string.h>

#include "nalloc/internal/bitmap_plane.h"
#include "nalloc/internal/large_partition.h"
#include "nalloc/internal/metadata_plane.h"

/* A named packing point lets Clang fold repeated two-byte return sequences. */
static nalloc_allocation_result
nalloc_allocation_pack(nalloc_allocation_outcome outcome,
                       nalloc_vm_status operation_status) {
  return (nalloc_allocation_result){outcome, operation_status};
}

_Static_assert(NALLOC_SMALL_OK == NALLOC_DISPATCH_OK &&
                   NALLOC_LARGE_OK == NALLOC_DISPATCH_OK &&
                   NALLOC_SMALL_UNSUPPORTED_SIZE ==
                       NALLOC_DISPATCH_UNSUPPORTED &&
                   NALLOC_LARGE_UNSUPPORTED_SIZE ==
                       NALLOC_DISPATCH_UNSUPPORTED &&
                   NALLOC_SMALL_UNAVAILABLE == NALLOC_DISPATCH_UNAVAILABLE &&
                   NALLOC_LARGE_UNAVAILABLE == NALLOC_DISPATCH_UNAVAILABLE &&
                   NALLOC_SMALL_RETRYABLE == NALLOC_DISPATCH_RETRYABLE &&
                   NALLOC_LARGE_RETRYABLE == NALLOC_DISPATCH_RETRYABLE &&
                   NALLOC_SMALL_QUARANTINED == NALLOC_DISPATCH_QUARANTINED &&
                   NALLOC_LARGE_QUARANTINED == NALLOC_DISPATCH_QUARANTINED &&
                   NALLOC_SMALL_FAILED == NALLOC_DISPATCH_FAILED &&
                   NALLOC_LARGE_FAILED == NALLOC_DISPATCH_FAILED,
               "allocation mechanisms share the dispatch outcome prefix");

_Static_assert(NALLOC_MEDIUM_CONTAINER_MIN_BYTES ==
                   (size_t)NALLOC_CHUNK_PAGES * NALLOC_SIZE_CLASS_PAGE_BYTES,
               "medium containers use one complete geometry chunk");

#define NALLOC_SMALL_TRANSITION_VARIABLE_CONTAINER_LIMIT                       \
  NALLOC_LARGE_CANDIDATE_SCAN_BUDGET
#define NALLOC_SMALL_TRANSITION_VARIABLE_PAGE_LIMIT UINT32_C(4096)
#define NALLOC_UPPER_SMALL_METADATA_ANCHORS                                    \
  (NALLOC_PAGE_CONTAINER_PAGES / NALLOC_SIZE_CLASS_MAX_SLAB_PAGES)
#define NALLOC_UPPER_SMALL_METADATA_BYTES                                      \
  ((size_t)NALLOC_UPPER_SMALL_METADATA_ANCHORS * (size_t)UINT8_C(2) *          \
   NALLOC_SIZE_CLASS_PAGE_BYTES)

_Static_assert((size_t)NALLOC_SMALL_TRANSITION_VARIABLE_PAGE_LIMIT
                       *NALLOC_LARGE_ZONE_PAGE_BYTES ==
                   NALLOC_LARGE_CONTAINER_MIN_BYTES,
               "one small epoch transition may reclaim one shared container");
_Static_assert(NALLOC_PAGE_CONTAINER_PAGES % NALLOC_SIZE_CLASS_MAX_SLAB_PAGES ==
                       0U &&
                   NALLOC_UPPER_SMALL_METADATA_ANCHORS == UINT32_C(32),
               "upper-small metadata primes 32 aligned slab anchors");
_Static_assert(NALLOC_UPPER_SMALL_METADATA_BYTES == (size_t)UINT32_C(262144),
               "upper-small metadata has a 256 KiB container ceiling");

bool nalloc_allocation_runtime_is_canonical(
    const nalloc_allocation_runtime *runtime) {
  return runtime != NULL && nalloc_small_runtime_is_canonical(runtime->small) &&
         nalloc_large_runtime_is_canonical(runtime->large) &&
         nalloc_allocation_policy_record_is_canonical(runtime->policy) &&
         runtime->small->layout == runtime->large->layout &&
         runtime->small->large == runtime->large &&
         runtime->small->backend == runtime->large->backend;
}

nalloc_retention_result
nalloc_allocation_try_reclaim_owner(const nalloc_allocation_runtime *runtime,
                                    nalloc_thread *thread,
                                    const nalloc_retention_policy *policy) {
  if (!nalloc_retention_policy_is_canonical(policy) ||
      !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    nalloc_retention_result invalid = {0};
    invalid.outcome = NALLOC_RETENTION_INVALID;
    invalid.operation_status = NALLOC_VM_INVALID_ARGUMENT;
    return invalid;
  }
  return nalloc_retention_reclaim_owner(policy, &thread->domain.arena,
                                        runtime->small->layout,
                                        runtime->small->backend);
}

nalloc_node_maintenance_status
nalloc_allocation_owner_maintenance(const nalloc_allocation_runtime *runtime,
                                    nalloc_thread *thread,
                                    nalloc_retention_result *retention) {
  uintptr_t owner_address = 0U;
  const uint16_t slot =
      nalloc_owner_registry_token_slot(thread->domain.arena.owner);
  if (!nalloc_geometry_layout_try_registry_record(runtime->small->layout, slot,
                                                  &owner_address)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  /* Registration in this prepared owner epoch proves its separately mapped
   * registry page committed and initialized. */
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_owner_registry_record *const owner =
      (nalloc_owner_registry_record *)owner_address;
  // NOLINTEND(performance-no-int-to-ptr)

  nalloc_node_maintenance_request request;
  const nalloc_node_maintenance_status read =
      nalloc_node_maintenance_owner_request_read(
          runtime->small->maintenance, owner, thread->domain.arena.owner,
          &request);
  if (read != NALLOC_NODE_MAINTENANCE_READY) {
    return read;
  }

  const nalloc_small_result retired =
      nalloc_thread_retire_empty(runtime->small, thread);
  if (retired.outcome != NALLOC_SMALL_OK) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }

  nalloc_retention_result observed = {0};
  if (request.kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT) {
    if (!nalloc_retention_owner_retained_pages(
            &thread->domain.arena, runtime->small->layout,
            &observed.retained_pages_observed)) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
    observed.outcome = NALLOC_RETENTION_OK;
    observed.operation_status = NALLOC_VM_OK;
  } else {
    observed = nalloc_retention_reclaim_owner(
        &request.owner_policy, &thread->domain.arena, runtime->small->layout,
        runtime->small->backend);
    if (observed.outcome == NALLOC_RETENTION_INVALID ||
        observed.reclaimed_pages > observed.retained_pages_observed) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
  }
  const uint16_t retained_pages =
      (uint16_t)(observed.retained_pages_observed - observed.reclaimed_pages);
  const nalloc_node_maintenance_status published =
      nalloc_node_maintenance_owner_report_publish(
          owner, thread->domain.arena.owner, &request, retained_pages,
          observed.outcome);
  if (published == NALLOC_NODE_MAINTENANCE_READY && retention != NULL) {
    *retention = observed;
  }
  return published;
}

static nalloc_allocation_result nalloc_allocation_allocate_large(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t container_min_bytes, nalloc_large_backing_policy backing_policy,
    uint32_t page_count, size_t size, size_t alignment, uintptr_t *address) {
  const nalloc_large_result result = nalloc_large_allocate_transition(
      runtime->large, thread->domain.arena.owner, &thread->large_active,
      container_min_bytes, backing_policy, page_count, size, alignment,
      address);
  return nalloc_allocation_pack(result.outcome, result.operation_status);
}

/* Shared containers may next serve fixed slots. Prime the independently
 * guarded bitmap pages needed by the maximum small class while the container
 * transition is already cold. Each page transaction owns its own failure;
 * partial best-effort completion remains safe and useful. */
static NALLOC_NOINLINE NALLOC_COLD void
nalloc_allocation_prime_upper_small_metadata(
    const nalloc_allocation_runtime *runtime, const nalloc_thread *thread) {
  if (nalloc_slab_ref_is_exhausted(thread->large_active.container)) {
    return;
  }
  const nalloc_page_id container =
      nalloc_slab_ref_page(thread->large_active.container);
  for (uint32_t offset = 0U; offset < NALLOC_PAGE_CONTAINER_PAGES;
       offset += NALLOC_SIZE_CLASS_MAX_SLAB_PAGES) {
    nalloc_bitmap_plane_records records;
    (void)nalloc_bitmap_plane_prepare(
        runtime->small->layout, nalloc_page_id_make(container.value + offset),
        thread->domain.arena.owner, runtime->small->backend, &records);
  }
}

static NALLOC_NOINLINE NALLOC_COLD void
nalloc_allocation_reclaim_empty_variable_containers(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread) {
  uint32_t reclaimed_pages = 0U;
  (void)nalloc_large_reclaim_owner_empty_containers(
      runtime->large, thread->domain.arena.owner, &thread->large_active,
      NALLOC_SMALL_TRANSITION_VARIABLE_CONTAINER_LIMIT,
      NALLOC_SMALL_TRANSITION_VARIABLE_PAGE_LIMIT, true, &reclaimed_pages);
}

static NALLOC_NOINLINE nalloc_allocation_result
nalloc_allocation_allocate_transition(const nalloc_allocation_runtime *runtime,
                                      nalloc_thread *thread,
                                      nalloc_allocation_route route,
                                      size_t size, size_t alignment,
                                      uintptr_t *address) {
  if (route.regime == NALLOC_ALLOCATION_SMALL) {
    if (!nalloc_small_slabs_has_shared(&thread->small) &&
        (!nalloc_slab_ref_is_exhausted(thread->large_active.container) ||
         !nalloc_slab_ref_is_exhausted(thread->large_active.candidate_head) ||
         !nalloc_slab_ref_is_exhausted(thread->large_active.candidate_tail))) {
      nalloc_allocation_reclaim_empty_variable_containers(runtime, thread);
    }
    const nalloc_small_result result = nalloc_small_allocate_class_transition(
        runtime->small, thread, route.size_class, address);
    return nalloc_allocation_pack(result.outcome, result.operation_status);
  }
  if (nalloc_small_slabs_has_shared(&thread->small) &&
      !nalloc_small_slabs_retire_empty_pass(
          &thread->small, &thread->domain.arena, runtime->small->layout)) {
    return nalloc_allocation_pack(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  }
  const bool first_container =
      nalloc_slab_ref_is_exhausted(thread->large_active.container) &&
      nalloc_slab_ref_is_exhausted(thread->large_active.candidate_head);
  const bool medium = route.regime == NALLOC_ALLOCATION_MEDIUM;
  const size_t container_min_bytes = medium ? NALLOC_MEDIUM_CONTAINER_MIN_BYTES
                                            : NALLOC_LARGE_CONTAINER_MIN_BYTES;
  const nalloc_large_backing_policy backing_policy =
      medium && first_container ? NALLOC_LARGE_BACKING_AVOID_HUGE
                                : NALLOC_LARGE_BACKING_PREFER_HUGE;
  const nalloc_allocation_result result = nalloc_allocation_allocate_large(
      runtime, thread, container_min_bytes, backing_policy, route.page_count,
      size, alignment, address);
  if (medium && first_container && result.outcome == NALLOC_DISPATCH_OK) {
    nalloc_allocation_prime_upper_small_metadata(runtime, thread);
  }
  return result;
}

static NALLOC_NOINLINE NALLOC_COLD nalloc_allocation_result
nalloc_allocation_maintenance_transition(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    nalloc_allocation_route route, size_t size, size_t alignment,
    uintptr_t *address) {
  (void)nalloc_allocation_owner_maintenance(runtime, thread, NULL);
  return nalloc_allocation_allocate_transition(runtime, thread, route, size,
                                               alignment, address);
}

nalloc_allocation_result
nalloc_allocation_allocate_slow(const nalloc_allocation_runtime *runtime,
                                nalloc_thread *thread,
                                nalloc_allocation_route route, size_t size,
                                size_t alignment, uintptr_t *address) {
  if (nalloc_node_maintenance_requested(runtime->small->maintenance)) {
    return nalloc_allocation_maintenance_transition(runtime, thread, route,
                                                    size, alignment, address);
  }
  return nalloc_allocation_allocate_transition(runtime, thread, route, size,
                                               alignment, address);
}

nalloc_allocation_result nalloc_allocation_allocate_small_exhausted(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, uintptr_t *address) {
  if (nalloc_node_maintenance_requested(runtime->small->maintenance)) {
    (void)nalloc_allocation_owner_maintenance(runtime, thread, NULL);
    const nalloc_small_result allocated =
        nalloc_small_allocate_class_transition(runtime->small, thread,
                                               size_class, address);
    return nalloc_allocation_pack(allocated.outcome,
                                  allocated.operation_status);
  }
  const nalloc_small_result allocated = nalloc_small_allocate_class_exhausted(
      runtime->small, thread, size_class, address);
  return nalloc_allocation_pack(allocated.outcome, allocated.operation_status);
}

/* Runtime allocation parameters deliberately retain the public size/alignment
 * shape; regime free routing deliberately retains address/kind as compact
 * values. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_allocation_result
nalloc_allocation_allocate_registered(const nalloc_allocation_runtime *runtime,
                                      nalloc_thread *thread, size_t size,
                                      size_t alignment, uintptr_t *address) {
  return nalloc_allocation_allocate(runtime, thread, size, alignment, address);
}

nalloc_allocation_result
nalloc_allocation_try_allocate(const nalloc_allocation_runtime *runtime,
                               nalloc_thread *thread, size_t size,
                               size_t alignment, uintptr_t *address) {
  const size_t effective_size = size == 0U ? 1U : size;
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED ||
      !nalloc_size_is_power_of_two(alignment)) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_UNSUPPORTED, NALLOC_VM_OK);
  }
  return nalloc_allocation_allocate_registered(runtime, thread, effective_size,
                                               alignment, address);
}

static bool
nalloc_allocation_descriptor_read(const nalloc_geometry_layout *layout,
                                  uintptr_t address,
                                  nalloc_page_descriptor *descriptor) {
  nalloc_page_id page = nalloc_page_id_invalid();
  uintptr_t descriptor_address = 0U;
  if (layout == NULL || descriptor == NULL ||
      !nalloc_geometry_try_page_id(&layout->geometry, address, &page) ||
      !nalloc_geometry_try_descriptor(&layout->geometry, page,
                                      &descriptor_address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     descriptor_address)) {
    return false;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *descriptor = *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}

static nalloc_allocation_result
nalloc_allocation_deallocate_kind(const nalloc_allocation_runtime *runtime,
                                  nalloc_thread *thread, uintptr_t address,
                                  nalloc_page_kind kind, bool validate) {
  switch (kind) {
  case NALLOC_PAGE_KIND_SLAB:
    if (validate &&
        !nalloc_small_try_deallocate(runtime->small, thread, address)) {
      return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
    }
    if (!validate) {
      nalloc_small_deallocate_routed(thread, runtime->small->layout, address);
    }
    return nalloc_allocation_pack(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  case NALLOC_PAGE_KIND_SLOT_RANGE:
    if (validate) {
      const nalloc_large_result result = nalloc_large_try_deallocate(
          runtime->large, thread->domain.arena.owner, address);
      return nalloc_allocation_pack(result.outcome, result.operation_status);
    }
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  default:
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_allocation_result
nalloc_allocation_deallocate_page(const nalloc_allocation_runtime *runtime,
                                  nalloc_thread *thread, uintptr_t address,
                                  nalloc_page_id page) {
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&runtime->small->layout->geometry, page);
  // Descriptor publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  if (nalloc_page_descriptor_kind(descriptor) == NALLOC_PAGE_KIND_SLAB) {
    nalloc_small_deallocate_described(thread, runtime->small->layout, address,
                                      page, descriptor);
    return nalloc_allocation_pack(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  if (nalloc_page_descriptor_kind(descriptor) == NALLOC_PAGE_KIND_SLOT_RANGE) {
    nalloc_large_deallocate_described(runtime->large->layout,
                                      thread->domain.arena.owner,
                                      &thread->large_active, page, descriptor);
    return nalloc_allocation_pack(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  return nalloc_allocation_deallocate_kind(
      runtime, thread, address, nalloc_page_descriptor_kind(descriptor), false);
}

nalloc_allocation_result
nalloc_allocation_deallocate(const nalloc_allocation_runtime *runtime,
                             nalloc_thread *thread, uintptr_t address) {
  if (address == 0U) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  const nalloc_page_id page =
      nalloc_geometry_page_id(&runtime->small->layout->geometry, address);
  return nalloc_allocation_deallocate_page(runtime, thread, address, page);
}

nalloc_allocation_result
nalloc_allocation_try_deallocate(const nalloc_allocation_runtime *runtime,
                                 nalloc_thread *thread, uintptr_t address) {
  if (!nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  if (address == 0U) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (!nalloc_allocation_descriptor_read(runtime->small->layout, address,
                                         &descriptor)) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  return nalloc_allocation_deallocate_kind(
      runtime, thread, address, nalloc_page_descriptor_kind(descriptor), true);
}

static bool
nalloc_allocation_try_inspect(const nalloc_allocation_runtime *runtime,
                              uintptr_t address, size_t *usable_size,
                              bool *fresh_zero_at_publication) {
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (usable_size == NULL || fresh_zero_at_publication == NULL ||
      !nalloc_allocation_runtime_is_canonical(runtime) || address == 0U ||
      !nalloc_allocation_descriptor_read(runtime->small->layout, address,
                                         &descriptor)) {
    return false;
  }
  size_t candidate_size = 0U;
  bool candidate_zero = false;
  switch (nalloc_page_descriptor_kind(descriptor)) {
  case NALLOC_PAGE_KIND_SLAB:
    if (!nalloc_small_slab_try_usable_size(runtime->small->layout, address,
                                           &candidate_size)) {
      return false;
    }
    break;
  case NALLOC_PAGE_KIND_SLOT_RANGE:
    if (!nalloc_large_usable_size(runtime->large, address, &candidate_size)) {
      return false;
    }
    /* Container publication can prove the initial physical lifetime zero, but
     * not that an individually reused slot remains zero. */
    candidate_zero = false;
    break;
  default:
    return false;
  }
  *usable_size = candidate_size;
  *fresh_zero_at_publication = candidate_zero;
  return true;
}

bool nalloc_allocation_try_usable_size(const nalloc_allocation_runtime *runtime,
                                       uintptr_t address, size_t *usable_size) {
  bool fresh_zero_at_publication = false;
  return nalloc_allocation_try_inspect(runtime, address, usable_size,
                                       &fresh_zero_at_publication);
}

static nalloc_allocation_result
nalloc_allocation_rollback_unpublished(const nalloc_allocation_runtime *runtime,
                                       nalloc_thread *thread, uintptr_t address,
                                       nalloc_allocation_result intended) {
  const nalloc_allocation_result rolled_back =
      nalloc_allocation_try_deallocate(runtime, thread, address);
  return rolled_back.outcome == NALLOC_DISPATCH_OK ? intended : rolled_back;
}

static bool
nalloc_allocation_fresh_zero(const nalloc_allocation_runtime *runtime,
                             uintptr_t address,
                             bool *fresh_zero_at_publication) {
  const nalloc_page_id page =
      nalloc_geometry_page_id(&runtime->small->layout->geometry, address);
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&runtime->small->layout->geometry, page);
  // Successful allocation publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_page_kind kind = nalloc_page_descriptor_kind(descriptor);
  if (kind == NALLOC_PAGE_KIND_SLAB) {
    *fresh_zero_at_publication = false;
    return true;
  }
  if (kind == NALLOC_PAGE_KIND_SLOT_RANGE) {
    *fresh_zero_at_publication = false;
    return true;
  }
  return false;
}

nalloc_allocation_result
nalloc_allocation_calloc(const nalloc_allocation_runtime *runtime,
                         nalloc_thread *thread, size_t count, size_t size,
                         uintptr_t *address) {
  size_t bytes = 0U;
  if (address == NULL) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  if (!nalloc_size_try_multiply(count, size, &bytes)) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_UNSUPPORTED,
                                  NALLOC_VM_OUT_OF_MEMORY);
  }
  const size_t effective_size = bytes == 0U ? 1U : bytes;
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_UNSUPPORTED, NALLOC_VM_OK);
  }
  uintptr_t allocated = 0U;
  const nalloc_allocation_result result = nalloc_allocation_allocate_registered(
      runtime, thread, effective_size, NALLOC_SIZE_CLASS_MIN_ALIGNMENT,
      &allocated);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    return result;
  }

  bool fresh_zero_at_publication = false;
  if (!nalloc_allocation_fresh_zero(runtime, allocated,
                                    &fresh_zero_at_publication)) {
    return nalloc_allocation_rollback_unpublished(
        runtime, thread, allocated,
        nalloc_allocation_pack(NALLOC_DISPATCH_QUARANTINED, NALLOC_VM_OK));
  }
  if (!fresh_zero_at_publication) {
    // This is user-visible calloc behavior, never allocator bookkeeping.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    (void)memset((void *)allocated, 0, effective_size);
    // NOLINTEND(performance-no-int-to-ptr)
  }
  *address = allocated;
  return result;
}

nalloc_allocation_result
nalloc_allocation_try_calloc(const nalloc_allocation_runtime *runtime,
                             nalloc_thread *thread, size_t count, size_t size,
                             uintptr_t *address) {
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  return nalloc_allocation_calloc(runtime, thread, count, size, address);
}

/* Alignment and size deliberately retain the standard aligned-allocation
 * order. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_allocation_result
nalloc_allocation_aligned_alloc(const nalloc_allocation_runtime *runtime,
                                nalloc_thread *thread, size_t alignment,
                                size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_size_is_power_of_two(alignment) ||
      (size & (alignment - 1U)) != 0U) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  const size_t effective_size = size == 0U ? 1U : size;
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_UNSUPPORTED, NALLOC_VM_OK);
  }
  return nalloc_allocation_allocate_registered(runtime, thread, effective_size,
                                               alignment, address);
}

nalloc_allocation_result
nalloc_allocation_posix_memalign(const nalloc_allocation_runtime *runtime,
                                 nalloc_thread *thread, size_t alignment,
                                 size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_size_is_power_of_two(alignment) ||
      alignment % sizeof(void *) != 0U) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  const size_t effective_size = size == 0U ? 1U : size;
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_UNSUPPORTED, NALLOC_VM_OK);
  }
  return nalloc_allocation_allocate_registered(runtime, thread, effective_size,
                                               alignment, address);
}

nalloc_allocation_result
nalloc_allocation_try_aligned_alloc(const nalloc_allocation_runtime *runtime,
                                    nalloc_thread *thread, size_t alignment,
                                    size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  return nalloc_allocation_aligned_alloc(runtime, thread, alignment, size,
                                         address);
}

nalloc_allocation_result
nalloc_allocation_try_posix_memalign(const nalloc_allocation_runtime *runtime,
                                     nalloc_thread *thread, size_t alignment,
                                     size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  return nalloc_allocation_posix_memalign(runtime, thread, alignment, size,
                                          address);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static bool
nalloc_allocation_usable_size(const nalloc_allocation_runtime *runtime,
                              uintptr_t address, size_t *usable_size) {
  const nalloc_page_id page =
      nalloc_geometry_page_id(&runtime->small->layout->geometry, address);
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&runtime->small->layout->geometry, page);
  // Valid live-pointer publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  switch (nalloc_page_descriptor_kind(descriptor)) {
  case NALLOC_PAGE_KIND_SLAB:
    *usable_size = nalloc_size_class_size(nalloc_size_class_record_for(
        nalloc_page_descriptor_slab_class(descriptor)));
    return true;
  case NALLOC_PAGE_KIND_SLOT_RANGE:
    *usable_size =
        (size_t)nalloc_page_descriptor_slot_range_slot_count(descriptor) *
        runtime->small->layout->page_size;
    return true;
  default:
    return false;
  }
}

/* Realloc deliberately retains the standard pointer/size/output shape. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_allocation_result
nalloc_allocation_reallocate(const nalloc_allocation_runtime *runtime,
                             nalloc_thread *thread, uintptr_t old_address,
                             size_t size, uintptr_t *address) {
  if (address == NULL) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  if (old_address == 0U) {
    const size_t effective_size = size == 0U ? 1U : size;
    return nalloc_allocation_allocate_registered(
        runtime, thread, effective_size, NALLOC_SIZE_CLASS_MIN_ALIGNMENT,
        address);
  }
  if (size == 0U) {
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate(runtime, thread, old_address);
    if (freed.outcome == NALLOC_DISPATCH_OK) {
      *address = 0U;
    }
    return freed;
  }
  if (size > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_UNSUPPORTED, NALLOC_VM_OK);
  }

  size_t old_usable_size = 0U;
  if (!nalloc_allocation_usable_size(runtime, old_address, &old_usable_size)) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  if (size <= old_usable_size) {
    *address = old_address;
    return nalloc_allocation_pack(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }

  uintptr_t allocated = 0U;
  const nalloc_allocation_result allocated_result =
      nalloc_allocation_allocate_registered(
          runtime, thread, size, NALLOC_SIZE_CLASS_MIN_ALIGNMENT, &allocated);
  if (allocated_result.outcome != NALLOC_DISPATCH_OK) {
    return allocated_result;
  }
  // Distinct simultaneous live allocations cannot overlap. Copying payload is
  // the user-visible realloc operation, not allocator bookkeeping.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  (void)memcpy((void *)allocated, (const void *)old_address, old_usable_size);
  // NOLINTEND(performance-no-int-to-ptr)

  const nalloc_allocation_result freed =
      nalloc_allocation_deallocate(runtime, thread, old_address);
  if (freed.outcome != NALLOC_DISPATCH_OK) {
    return nalloc_allocation_rollback_unpublished(runtime, thread, allocated,
                                                  freed);
  }
  *address = allocated;
  return allocated_result;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

/* Realloc deliberately retains the standard pointer/size/output shape. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_allocation_result
nalloc_allocation_try_reallocate(const nalloc_allocation_runtime *runtime,
                                 nalloc_thread *thread, uintptr_t old_address,
                                 size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  if (old_address == 0U) {
    return nalloc_allocation_reallocate(runtime, thread, old_address, size,
                                        address);
  }
  if (size == 0U) {
    const nalloc_allocation_result freed =
        nalloc_allocation_try_deallocate(runtime, thread, old_address);
    if (freed.outcome == NALLOC_DISPATCH_OK) {
      *address = 0U;
    }
    return freed;
  }

  size_t old_usable_size = 0U;
  bool fresh_zero_at_publication = false;
  if (!nalloc_allocation_try_inspect(runtime, old_address, &old_usable_size,
                                     &fresh_zero_at_publication)) {
    return nalloc_allocation_pack(NALLOC_DISPATCH_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT);
  }
  (void)old_usable_size;
  return nalloc_allocation_reallocate(runtime, thread, old_address, size,
                                      address);
}
// NOLINTEND(bugprone-easily-swappable-parameters)
