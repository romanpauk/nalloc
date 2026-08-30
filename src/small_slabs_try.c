#include "nalloc/internal/small_slabs.h"

/* Cold validating allocation boundaries are separate from the production
 * preload object's trusted refill path. Tests and untrusted internal callers
 * link this archive object; libnalloc.so does not need it. */

bool nalloc_small_slabs_try_allocate(const nalloc_small_slabs *slabs,
                                     const nalloc_geometry_layout *layout,
                                     nalloc_owner_token owner,
                                     nalloc_class_id size_class,
                                     uintptr_t *address) {
  if (slabs == NULL || address == NULL ||
      nalloc_size_class_try_record(size_class) == NULL) {
    return false;
  }
  const nalloc_page_id anchor = nalloc_small_slabs_page(slabs, size_class);
  return nalloc_page_id_is_valid(anchor) &&
         nalloc_small_slab_try_allocate_local(layout, owner, size_class, anchor,
                                              address);
}

nalloc_small_slab_result nalloc_small_slabs_allocate_slow(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  if (slabs == NULL || arena == NULL || address == NULL ||
      size_record == NULL || !nalloc_small_slabs_is_canonical(slabs, layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_small_slab_density_policy_is_canonical(
          policy, nalloc_size_class_slot_count(size_record))) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID,
                                      NALLOC_VM_INVALID_ARGUMENT};
  }
  const nalloc_page_id prior = nalloc_small_slabs_page(slabs, size_class);
  uint16_t available = 0U;
  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_small_slab_try_local_available(layout, arena->owner, size_class,
                                             prior, &available)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID, NALLOC_VM_OK};
  }
  return nalloc_small_slabs_allocate_transition(
      slabs, arena, layout, backend, size_class, start_entry, policy, address);
}
