#ifndef NALLOC_INTERNAL_ACTIVE_SLAB_H
#define NALLOC_INTERNAL_ACTIVE_SLAB_H

#include "nalloc/internal/slab.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_ACTIVE_SLAB_TABLE_BYTES                                         \
  ((size_t)NALLOC_SIZE_CLASS_COUNT * sizeof(nalloc_page_id))

/* Caller-owned thread-local policy state. IDs, rather than metadata pointers,
 * keep the complete C40 table at 160 bytes. Placement must keep different
 * threads' mutable tables from sharing cache lines. */
typedef struct {
  nalloc_page_id by_class[NALLOC_SIZE_CLASS_COUNT];
} nalloc_active_slab_table;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_active_slab_table) ==
              NALLOC_ACTIVE_SLAB_TABLE_BYTES);
static_assert(sizeof(nalloc_active_slab_table) == 160U);
#else
_Static_assert(sizeof(nalloc_active_slab_table) ==
                   NALLOC_ACTIVE_SLAB_TABLE_BYTES,
               "active slabs require exactly one page ID per class");
_Static_assert(sizeof(nalloc_active_slab_table) == 160U,
               "the generated C40 active table remains 160 bytes");
#endif

bool nalloc_active_slab_table_initialize(nalloc_active_slab_table *table);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_active_slab_table_is_canonical(const nalloc_active_slab_table *table,
                                      const nalloc_geometry_layout *layout);

/* Common allocation attempt. The caller has validated the table, class, and
 * descriptor ownership. A missing or exhausted active slab returns false
 * without changing output. */
static inline bool nalloc_active_slab_allocate_unchecked(
    const nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, uintptr_t *address) {
  const nalloc_page_id anchor = table->by_class[size_class.value];
  return nalloc_page_id_is_valid(anchor) &&
         nalloc_slab_allocate_local_unchecked(layout, size_class, anchor,
                                              address);
}

NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_allocate_checked(
    const nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, nalloc_class_id size_class, uintptr_t *address);

/* Reuses a valid non-full active slab. Otherwise creates a slab from the
 * already populated owner arena and publishes its ID only after the first
 * allocation succeeds. The old exhausted slab remains externally described
 * for the later partial/density selection policy. */
NALLOC_NOINLINE NALLOC_COLD nalloc_slab_result nalloc_active_slab_allocate_slow(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry, uintptr_t *address);

/* Retires only the selected empty slab and invalidates its ID after successful
 * descriptor retirement. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_retire_empty(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
