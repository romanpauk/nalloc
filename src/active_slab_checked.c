#include "nalloc/internal/active_slab.h"

/* Cold checked allocation boundaries are separate from the production
 * preload object's trusted refill path. Tests and untrusted internal callers
 * link this archive object; libnalloc.so does not need it. */

bool nalloc_active_slab_allocate_checked(const nalloc_active_slab_table *table,
                                         const nalloc_geometry_layout *layout,
                                         nalloc_owner_token owner,
                                         nalloc_class_id size_class,
                                         uintptr_t *address) {
  if (table == NULL || address == NULL ||
      nalloc_size_class_record_checked(size_class) == NULL) {
    return false;
  }
  const nalloc_page_id anchor =
      nalloc_active_slab_page_unchecked(table, size_class);
  return nalloc_page_id_is_valid(anchor) &&
         nalloc_slab_allocate_local_checked(layout, owner, size_class, anchor,
                                            address);
}

nalloc_slab_result nalloc_active_slab_allocate_slow(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_slab_density_policy *policy, uintptr_t *address) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_record_checked(size_class);
  if (table == NULL || arena == NULL || address == NULL ||
      size_record == NULL ||
      !nalloc_active_slab_table_is_canonical(table, layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_slab_density_policy_is_canonical(
          policy, nalloc_size_class_slot_count(size_record))) {
    return (nalloc_slab_result){NALLOC_SLAB_INVALID,
                                NALLOC_VM_INVALID_ARGUMENT};
  }
  const nalloc_page_id prior =
      nalloc_active_slab_page_unchecked(table, size_class);
  uint16_t available = 0U;
  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_slab_local_available_checked(layout, arena->owner, size_class,
                                           prior, &available)) {
    return (nalloc_slab_result){NALLOC_SLAB_INVALID, NALLOC_VM_OK};
  }
  return nalloc_active_slab_allocate_refill_unchecked(
      table, arena, layout, backend, size_class, start_entry, policy, address);
}
