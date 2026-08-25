#ifndef NALLOC_INTERNAL_ACTIVE_SLAB_H
#define NALLOC_INTERNAL_ACTIVE_SLAB_H

#include "nalloc/internal/slab.h"
#include "nalloc/internal/slab_density.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_ACTIVE_SLAB_ID_BYTES                                            \
  ((size_t)NALLOC_SIZE_CLASS_COUNT * sizeof(nalloc_page_id))
#define NALLOC_ACTIVE_SLAB_TABLE_BYTES                                         \
  (NALLOC_ACTIVE_SLAB_ID_BYTES * 2U + sizeof(uint64_t))

/* Caller-owned thread-local policy state. Compact IDs keep the active C40
 * subarray at 160 bytes and the complete active/hint table at 328 bytes.
 * Placement must keep different threads' mutable tables from sharing lines. */
typedef struct {
  nalloc_page_id by_class[NALLOC_SIZE_CLASS_COUNT];
  nalloc_page_id partial_hint[NALLOC_SIZE_CLASS_COUNT];
  uint64_t rescan_class_mask;
} nalloc_active_slab_table;

typedef struct {
  nalloc_page_id dense;
  nalloc_page_id empty;
  nalloc_page_id sparse;
  uint16_t dense_available;
  uint16_t sparse_available;
  uint16_t dense_count;
  uint16_t empty_count;
  uint16_t sparse_count;
  uint16_t reserved;
} nalloc_active_slab_candidates;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_active_slab_table) ==
              NALLOC_ACTIVE_SLAB_TABLE_BYTES);
static_assert(NALLOC_ACTIVE_SLAB_ID_BYTES == 160U);
static_assert(sizeof(nalloc_active_slab_candidates) == 24U);
#else
_Static_assert(sizeof(nalloc_active_slab_table) ==
                   NALLOC_ACTIVE_SLAB_TABLE_BYTES,
               "active slabs require exactly one page ID per class");
_Static_assert(NALLOC_ACTIVE_SLAB_ID_BYTES == 160U,
               "the generated C40 active ID array remains 160 bytes");
_Static_assert(sizeof(nalloc_active_slab_candidates) == 24U,
               "density scan returns three compact candidate IDs");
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

static inline void
nalloc_active_slab_note_return_unchecked(nalloc_active_slab_table *table,
                                         nalloc_class_id size_class,
                                         nalloc_page_id anchor, bool was_full) {
  if (!was_full ||
      nalloc_page_id_equal(table->by_class[size_class.value], anchor)) {
    return;
  }
  const nalloc_page_id prior = table->partial_hint[size_class.value];
  if (nalloc_page_id_is_valid(prior) && !nalloc_page_id_equal(prior, anchor)) {
    table->rescan_class_mask |= UINT64_C(1) << size_class.value;
  }
  table->partial_hint[size_class.value] = anchor;
}

/* Owner-only cleanup after the exact slab was already retired. Repair bits are
 * advisory and may remain until the complete table is reset or rescanned. */
static inline void
nalloc_active_slab_forget_unchecked(nalloc_active_slab_table *table,
                                    nalloc_class_id size_class,
                                    nalloc_page_id anchor) {
  if (nalloc_page_id_equal(table->by_class[size_class.value], anchor)) {
    table->by_class[size_class.value] = nalloc_page_id_invalid();
  }
  if (nalloc_page_id_equal(table->partial_hint[size_class.value], anchor)) {
    table->partial_hint[size_class.value] = nalloc_page_id_invalid();
  }
}

/* Common same-owner return after descriptor routing established the exact
 * class, anchor, and object start. */
static inline void nalloc_active_slab_return_local_unchecked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, uintptr_t address) {
  const bool was_full =
      nalloc_slab_local_record_unchecked(layout, anchor)->nonempty_word_mask ==
      0U;
  nalloc_slab_return_local_unchecked(layout, size_class, anchor, address);
  nalloc_active_slab_note_return_unchecked(table, size_class, anchor, was_full);
}

NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_allocate_checked(
    const nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, nalloc_class_id size_class, uintptr_t *address);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_return_local_checked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, uintptr_t address);

/* Scans at most eight owner-local chunks and returns the densest dense and
 * sparse partial slabs plus the first empty slab. The excluded anchor is
 * normally the exhausted active slab. Output remains unchanged on corruption.
 */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_candidates_scan(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id excluded,
    const nalloc_slab_density_policy *policy,
    nalloc_active_slab_candidates *candidates);

/* Reuses a valid non-full active slab. Otherwise creates a slab from the
 * already populated owner arena and publishes its ID only after the first
 * allocation succeeds. The old exhausted slab remains externally described
 * for the later partial/density selection policy. */
NALLOC_NOINLINE NALLOC_COLD nalloc_slab_result nalloc_active_slab_allocate_slow(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_slab_density_policy *policy, uintptr_t *address);

/* Retires only the selected empty slab and invalidates its ID after successful
 * descriptor retirement. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_retire_empty(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_retire_known_empty(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id anchor);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
