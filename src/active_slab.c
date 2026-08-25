#include "nalloc/internal/active_slab.h"

static nalloc_slab_result
nalloc_active_slab_result(nalloc_slab_outcome outcome,
                          nalloc_vm_status operation_status) {
  return (nalloc_slab_result){outcome, operation_status};
}

bool nalloc_active_slab_table_initialize(nalloc_active_slab_table *table) {
  if (table == NULL) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    table->by_class[index] = nalloc_page_id_invalid();
  }
  return true;
}

bool nalloc_active_slab_table_is_canonical(
    const nalloc_active_slab_table *table,
    const nalloc_geometry_layout *layout) {
  if (table == NULL || layout == NULL || layout->geometry.page_count == 0U) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    const nalloc_page_id anchor = table->by_class[index];
    if (nalloc_page_id_is_valid(anchor) &&
        anchor.value >= layout->geometry.page_count) {
      return false;
    }
  }
  return true;
}

bool nalloc_active_slab_allocate_checked(const nalloc_active_slab_table *table,
                                         const nalloc_geometry_layout *layout,
                                         nalloc_owner_token owner,
                                         nalloc_class_id size_class,
                                         uintptr_t *address) {
  if (table == NULL || address == NULL ||
      nalloc_size_class_record_checked(size_class) == NULL) {
    return false;
  }
  const nalloc_page_id anchor = table->by_class[size_class.value];
  return nalloc_page_id_is_valid(anchor) &&
         nalloc_slab_allocate_local_checked(layout, owner, size_class, anchor,
                                            address);
}

static nalloc_slab_result nalloc_active_slab_abort_created(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor) {
  (void)nalloc_slab_retire_empty(arena, layout, size_class, anchor);
  return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
}

nalloc_slab_result nalloc_active_slab_allocate_slow(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry, uintptr_t *address) {
  if (table == NULL || arena == NULL || address == NULL ||
      nalloc_size_class_record_checked(size_class) == NULL ||
      !nalloc_active_slab_table_is_canonical(table, layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout)) {
    return nalloc_active_slab_result(NALLOC_SLAB_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT);
  }

  const nalloc_page_id prior = table->by_class[size_class.value];
  if (nalloc_page_id_is_valid(prior)) {
    uint16_t available = 0U;
    if (!nalloc_slab_local_available_checked(layout, arena->owner, size_class,
                                             prior, &available)) {
      return nalloc_active_slab_result(NALLOC_SLAB_INVALID, NALLOC_VM_OK);
    }
    if (available != 0U) {
      uintptr_t candidate = 0U;
      if (!nalloc_slab_allocate_local_unchecked(layout, size_class, prior,
                                                &candidate)) {
        return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
      }
      *address = candidate;
      return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
    }
  }

  nalloc_page_id replacement = nalloc_page_id_invalid();
  const nalloc_slab_result created = nalloc_slab_create(
      arena, layout, backend, size_class, start_entry, &replacement);
  if (created.outcome != NALLOC_SLAB_OK) {
    return created;
  }
  uintptr_t candidate = 0U;
  if (!nalloc_slab_allocate_local_unchecked(layout, size_class, replacement,
                                            &candidate)) {
    return nalloc_active_slab_abort_created(arena, layout, size_class,
                                            replacement);
  }
  table->by_class[size_class.value] = replacement;
  *address = candidate;
  return created;
}

bool nalloc_active_slab_retire_empty(nalloc_active_slab_table *table,
                                     nalloc_page_arena *arena,
                                     const nalloc_geometry_layout *layout,
                                     nalloc_class_id size_class) {
  if (table == NULL || arena == NULL ||
      nalloc_size_class_record_checked(size_class) == NULL) {
    return false;
  }
  const nalloc_page_id anchor = table->by_class[size_class.value];
  if (!nalloc_page_id_is_valid(anchor) ||
      !nalloc_slab_retire_empty(arena, layout, size_class, anchor)) {
    return false;
  }
  table->by_class[size_class.value] = nalloc_page_id_invalid();
  return true;
}
