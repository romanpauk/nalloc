#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "experiments/vm/discard_model.h"
#include "nalloc/internal/small_runtime.h"

typedef struct {
  nalloc_fault_count faults;
  nalloc_mapping_observation mapping;
} cold_payload_observation;

static bool observe_operation(nalloc_fault_count before,
                              nalloc_fault_count after,
                              const nalloc_discard_region *payload,
                              cold_payload_observation *observation) {
  return nalloc_fault_count_delta(after, before, &observation->faults) &&
         nalloc_discard_region_observe(payload, &observation->mapping);
}

static void print_observation(const char *stage,
                              cold_payload_observation observation) {
  printf(
      "stage,%s,minor=%" PRIu64 ",major=%" PRIu64
      ",separate=%u,resident_pages=%zu,page_count=%zu,rss_bytes=%" PRIu64 "\n",
      stage, observation.faults.minor, observation.faults.major,
      observation.faults.separate ? 1U : 0U, observation.mapping.resident_pages,
      observation.mapping.page_count, observation.mapping.rss_bytes);
}

int main(void) {
  const nalloc_vm_backend *const backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout = {0};
  nalloc_node_pool pool = {0};
  nalloc_small_slab_density_policy density[NALLOC_SIZE_CLASS_COUNT] = {{0}};
  nalloc_small_runtime runtime = {0};
  nalloc_thread owner = {0};
  nalloc_thread peer = {0};
  nalloc_discard_region payload = {0};
  nalloc_mapping_observation filled = {0};
  nalloc_mapping_observation discarded = {0};
  cold_payload_observation remote = {0};
  cold_payload_observation drain = {0};
  cold_payload_observation control = {0};
  nalloc_fault_count warm_faults = {0};
  nalloc_fault_count before = {0};
  nalloc_fault_count after = {0};
  uintptr_t object = 0U;
  uintptr_t reused = 0U;
  uintptr_t slab_base = 0U;
  size_t slab_bytes = 0U;
  bool object_live = false;
  bool success = false;
  int error_code = 0;

  if (backend == NULL ||
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout) !=
          NALLOC_VM_OK ||
      nalloc_node_pool_bootstrap(
          backend, &layout, (nalloc_node_pool_config){0U, 1U, 0U, 2U}, &pool)
              .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY) {
    fprintf(stderr, "cold-payload runtime bootstrap failed\n");
    goto cleanup;
  }
  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_size_class_record *const record =
        nalloc_size_class_record_for(nalloc_class_id_make(value));
    const uint16_t slots = nalloc_size_class_slot_count(record);
    density[value] = (nalloc_small_slab_density_policy){
        (uint16_t)((slots * UINT16_C(3) + UINT16_C(3)) / UINT16_C(4)), false,
        0U};
  }
  nalloc_node_pool_components node = {0};
  if (!nalloc_node_pool_resolve(&pool, &layout, &node)) {
    fprintf(stderr, "cold-payload node resolution failed\n");
    goto cleanup;
  }
  runtime = (nalloc_small_runtime){
      &layout, &pool, node.maintenance, backend, density, NULL, 1U, 0U};
  if (!nalloc_thread_initialize(&owner) || !nalloc_thread_initialize(&peer) ||
      nalloc_thread_register(&runtime, 0U, &owner).outcome != NALLOC_SMALL_OK ||
      nalloc_thread_register(&runtime, 1U, &peer).outcome != NALLOC_SMALL_OK ||
      nalloc_small_allocate_class_transition(
          &runtime, &owner,
          nalloc_size_class_map_small(NALLOC_SIZE_CLASS_SMALL_LIMIT), &object)
              .outcome != NALLOC_SMALL_OK) {
    fprintf(stderr, "cold-payload runtime initialization failed\n");
    goto cleanup;
  }
  object_live = true;

  /* Warm the exact metadata-only route/drain and observation paths. */
  nalloc_small_deallocate_routed(&peer, &layout, object);
  object_live = false;
  if (nalloc_small_allocate_class_transition(
          &runtime, &owner,
          nalloc_size_class_map_small(NALLOC_SIZE_CLASS_SMALL_LIMIT), &object)
          .outcome != NALLOC_SMALL_OK) {
    fprintf(stderr, "cold-payload warmup drain failed\n");
    goto cleanup;
  }
  object_live = true;

  const nalloc_page_id page = nalloc_geometry_page_id(&layout.geometry, object);
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&layout.geometry, page);
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_page_id anchor = nalloc_geometry_page_id_in_same_chunk(
      page, nalloc_page_descriptor_slab_anchor(descriptor));
  slab_base = nalloc_geometry_page_address(&layout.geometry, anchor);
  slab_bytes =
      nalloc_size_class_slab_bytes(nalloc_size_class_record_for(size_class));
  payload = (nalloc_discard_region){
      (void *)slab_base, slab_bytes, layout.page_size, NULL, 0U, false};
  if (size_class.value != NALLOC_SIZE_CLASS_COUNT - 1U || object != slab_base ||
      !nalloc_discard_region_fill(&payload, NALLOC_DISCARD_PATTERN) ||
      !nalloc_discard_region_observe(&payload, &filled) ||
      !nalloc_fault_count_read(&warm_faults) ||
      !nalloc_discard_region_apply(&payload, NALLOC_DISCARD_EAGER,
                                   &error_code) ||
      !nalloc_discard_region_observe(&payload, &discarded)) {
    fprintf(stderr, "cold-payload discard preparation failed (error=%d)\n",
            error_code);
    goto cleanup;
  }

  if (!nalloc_fault_count_read(&before)) {
    goto cleanup;
  }
  nalloc_small_deallocate_routed(&peer, &layout, object);
  object_live = false;
  if (!nalloc_fault_count_read(&after) ||
      !observe_operation(before, after, &payload, &remote)) {
    fprintf(stderr, "cold-payload remote-free observation failed\n");
    goto cleanup;
  }

  if (!nalloc_fault_count_read(&before)) {
    goto cleanup;
  }
  if (nalloc_small_allocate_class_transition(
          &runtime, &owner,
          nalloc_size_class_map_small(NALLOC_SIZE_CLASS_SMALL_LIMIT), &reused)
          .outcome != NALLOC_SMALL_OK) {
    fprintf(stderr, "cold-payload owner-drain observation failed\n");
    goto cleanup;
  }
  object = reused;
  object_live = true;
  if (!nalloc_fault_count_read(&after) ||
      !observe_operation(before, after, &payload, &drain)) {
    fprintf(stderr, "cold-payload owner-drain observation failed\n");
    goto cleanup;
  }

  if (payload.needs_commit) {
    if (nalloc_vm_commit(backend, slab_base, slab_bytes) != NALLOC_VM_OK) {
      fprintf(stderr, "cold-payload control recommit failed\n");
      goto cleanup;
    }
    payload.needs_commit = false;
  }
  size_t written_pages = 0U;
  if (!nalloc_fault_count_read(&before) ||
      !nalloc_discard_region_write_pages(
          &payload, NALLOC_DISCARD_RETOUCH_PATTERN, &written_pages) ||
      !nalloc_fault_count_read(&after) ||
      !observe_operation(before, after, &payload, &control)) {
    fprintf(stderr, "cold-payload refault control failed\n");
    goto cleanup;
  }

  printf("environment,page_size=%zu,slab_bytes=%zu,pages=%zu,class=%u\n",
         layout.page_size, slab_bytes, payload.bytes / payload.page_size,
         (unsigned int)size_class.value);
  printf("residency,filled=%zu,discarded=%zu\n", filled.resident_pages,
         discarded.resident_pages);
  print_observation("remote_free", remote);
  print_observation("owner_drain_reuse", drain);
  print_observation("payload_write_control", control);
  printf("result,same_address=%u,written_pages=%zu\n",
         reused == slab_base ? 1U : 0U, written_pages);
  success = discarded.resident_pages == 0U &&
            remote.mapping.resident_pages == 0U &&
            drain.mapping.resident_pages == 0U && remote.faults.minor == 0U &&
            remote.faults.major == 0U && drain.faults.minor == 0U &&
            drain.faults.major == 0U && reused == slab_base &&
            written_pages == payload.bytes / payload.page_size &&
            control.mapping.resident_pages == control.mapping.page_count;

cleanup:
  if (object_live && owner.state == NALLOC_THREAD_REGISTERED) {
    nalloc_small_deallocate(&owner, &layout, object);
  }
  if (peer.state == NALLOC_THREAD_REGISTERED) {
    (void)nalloc_thread_close(&runtime, &peer);
  }
  if (owner.state == NALLOC_THREAD_REGISTERED) {
    (void)nalloc_thread_close(&runtime, &owner);
  }
  if (nalloc_node_pool_has_reservation(&pool)) {
    (void)nalloc_node_pool_release(backend, &pool);
  }
  if (nalloc_geometry_layout_has_reservations(&layout)) {
    (void)nalloc_geometry_layout_release(backend, &layout);
  }
  return success ? 0 : 1;
}
