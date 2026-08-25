#ifndef NALLOC_INTERNAL_ACTIVE_SLAB_H
#define NALLOC_INTERNAL_ACTIVE_SLAB_H

#include "nalloc/internal/slab.h"
#include "nalloc/internal/slab_density.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_ACTIVE_SLAB_SLOT_COUNT                                          \
  ((size_t)NALLOC_SIZE_CLASS_COUNT + (size_t)UINT8_C(1))
#define NALLOC_ACTIVE_SLAB_SENTINEL_CLASS NALLOC_SIZE_CLASS_SENTINEL
#define NALLOC_ACTIVE_SLAB_REF_BYTES                                           \
  (NALLOC_ACTIVE_SLAB_SLOT_COUNT * sizeof(nalloc_active_ref))
#define NALLOC_ACTIVE_SLAB_ID_BYTES                                            \
  ((size_t)NALLOC_SIZE_CLASS_COUNT * sizeof(nalloc_page_id))
#define NALLOC_ACTIVE_SLAB_TABLE_BYTES                                         \
  ((NALLOC_ACTIVE_SLAB_REF_BYTES + NALLOC_ACTIVE_SLAB_ID_BYTES +               \
    sizeof(uint64_t) + (size_t)UINT8_C(7)) &                                   \
   ~(size_t)UINT8_C(7))
#define NALLOC_ACTIVE_SLAB_REORDER_MASK                                        \
  ((UINT64_C(1) << NALLOC_SIZE_CLASS_COUNT) - UINT64_C(1))
#define NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_SHIFT NALLOC_SIZE_CLASS_COUNT
#define NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_CAPACITY                              \
  ((uint16_t)NALLOC_PAGE_ARENA_CHUNK_CAPACITY * (uint16_t)NALLOC_CHUNK_PAGES)
#define NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_MASK                                  \
  ((uint64_t)(NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_CAPACITY - UINT16_C(1))         \
   << NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_SHIFT)
#define NALLOC_ACTIVE_SLAB_POLICY_MASK                                         \
  (NALLOC_ACTIVE_SLAB_REORDER_MASK | NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_MASK)

/* Caller-owned thread-local policy state. Biased compact references keep zero
 * naturally exhausted, including before thread registration. C40 live class
 * slots plus one permanently exhausted non-small sentinel consume 164 bytes.
 * A candidate head starts an owner-only compact-ID chain stored in existing
 * external local-record padding. A low C40 reorder bit requests
 * density sorting of that complete chain after occupancy changed. The high 12
 * bits encode an owner-only remote polling cursor.
 * Placement must keep different threads' mutable tables from sharing lines. */
typedef struct {
  nalloc_active_ref by_class[NALLOC_ACTIVE_SLAB_SLOT_COUNT];
  nalloc_page_id candidate_head[NALLOC_SIZE_CLASS_COUNT];
  uint32_t reserved;
  uint64_t policy_word;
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
static_assert(NALLOC_SIZE_CLASS_COUNT + 12U <= 64U);
static_assert(sizeof(nalloc_active_slab_table) ==
              NALLOC_ACTIVE_SLAB_TABLE_BYTES);
static_assert(NALLOC_ACTIVE_SLAB_REF_BYTES == 164U);
static_assert(NALLOC_ACTIVE_SLAB_ID_BYTES == 160U);
static_assert(offsetof(nalloc_active_slab_table, reserved) == 324U);
static_assert(offsetof(nalloc_active_slab_table, policy_word) == 328U);
static_assert(sizeof(nalloc_active_slab_candidates) == 24U);
#else
_Static_assert(NALLOC_SIZE_CLASS_COUNT + 12U <= 64U,
               "reorder flags and remote cursor fit one policy word");
_Static_assert(sizeof(nalloc_active_slab_table) ==
                   NALLOC_ACTIVE_SLAB_TABLE_BYTES,
               "active slabs require exactly one page ID per class");
_Static_assert(NALLOC_ACTIVE_SLAB_REF_BYTES == 164U,
               "C40 active references and one sentinel remain compact");
_Static_assert(NALLOC_ACTIVE_SLAB_ID_BYTES == 160U,
               "the generated C40 candidate ID array remains 160 bytes");
_Static_assert(offsetof(nalloc_active_slab_table, reserved) == 324U,
               "the active table names its alignment word");
_Static_assert(offsetof(nalloc_active_slab_table, policy_word) == 328U,
               "the policy word remains naturally aligned");
_Static_assert(sizeof(nalloc_active_slab_candidates) == 24U,
               "density scan returns three compact candidate IDs");
#endif

static inline uint64_t
nalloc_active_slab_reorder_mask(const nalloc_active_slab_table *table) {
  return table->policy_word & NALLOC_ACTIVE_SLAB_REORDER_MASK;
}

static inline uint16_t
nalloc_active_slab_remote_cursor(const nalloc_active_slab_table *table) {
  const uint64_t packed =
      table->policy_word & NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_MASK;
  return (uint16_t)(packed >> NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_SHIFT);
}

bool nalloc_active_slab_table_initialize(nalloc_active_slab_table *table);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_active_slab_table_is_canonical(const nalloc_active_slab_table *table,
                                      const nalloc_geometry_layout *layout);

static inline nalloc_page_id
nalloc_active_slab_page_unchecked(const nalloc_active_slab_table *table,
                                  nalloc_class_id size_class) {
  const nalloc_active_ref active = table->by_class[size_class.value];
  return nalloc_active_ref_is_exhausted(active)
             ? nalloc_page_id_invalid()
             : nalloc_active_ref_page_unchecked(active);
}

static inline void
nalloc_active_slab_publish_unchecked(nalloc_active_slab_table *table,
                                     nalloc_class_id size_class,
                                     nalloc_page_id page) {
  table->by_class[size_class.value] = nalloc_active_ref_from_page(page);
}

/* Common allocation attempt. The caller has validated the table, class, and
 * descriptor ownership. A missing or exhausted active slab returns false
 * without changing output. */
static inline bool nalloc_active_slab_allocate_unchecked(
    const nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, uintptr_t *address) {
  const nalloc_active_ref active = table->by_class[size_class.value];
  if (nalloc_active_ref_is_exhausted(active)) {
    return false;
  }
  return nalloc_slab_allocate_local_unchecked(
      layout, size_class, nalloc_active_ref_page_unchecked(active), address);
}

/* Leaf-only public fast attempt. Prepared bitmap exhaustion is a transition
 * just like an exhausted active reference: no helper is called from here. */
static inline bool nalloc_active_slab_allocate_prepared_unchecked(
    const nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, uintptr_t *address) {
  const nalloc_active_ref active = table->by_class[size_class.value];
  if (nalloc_active_ref_is_exhausted(active)) {
    return false;
  }
  return nalloc_slab_allocate_local_prepared_unchecked(
      layout, size_class, nalloc_active_ref_page_unchecked(active), address);
}

/* A non-active slab has just made its owner-local full-to-partial transition.
 * Link it into the complete owner-only candidate chain without inspecting
 * payload or shared remote state. The caller has already returned the slot. */
NALLOC_NOINLINE void nalloc_active_slab_note_transition_unchecked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor);

static inline void nalloc_active_slab_note_return_unchecked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, bool was_full) {
  if (nalloc_active_ref_matches_page(table->by_class[size_class.value],
                                     anchor)) {
    return;
  }
  if (!was_full) {
    table->policy_word |= UINT64_C(1) << size_class.value;
    return;
  }
  nalloc_active_slab_note_transition_unchecked(table, layout, size_class,
                                               anchor);
}

/* The active ID is the prepared owner-local return ticket published by refill.
 * A match proves stable owner, class, anchor, and local-record routing for this
 * epoch. Active return therefore mutates only the local bitmap; it need not
 * inspect prior fullness or candidate policy. A mismatch changes nothing and
 * requires general owner/remote routing. */
static inline bool nalloc_active_slab_return_prepared_unchecked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, uintptr_t address) {
  if (!nalloc_active_ref_matches_page(table->by_class[size_class.value],
                                      anchor)) {
    return false;
  }
  nalloc_slab_return_local_unchecked(layout, size_class, anchor, address);
  return true;
}

/* The caller established that this is an owner-local non-active slab. Its
 * first full-to-partial transition links the complete candidate chain; later
 * returns request density reorder. */
static inline void nalloc_active_slab_return_nonactive_unchecked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, uintptr_t address) {
  const bool was_full = !nalloc_local_bitmap_has_available_unchecked(
      nalloc_slab_local_record_unchecked(layout, anchor));
  nalloc_slab_return_local_unchecked(layout, size_class, anchor, address);
  if (!was_full) {
    table->policy_word |= UINT64_C(1) << size_class.value;
    return;
  }
  nalloc_active_slab_note_transition_unchecked(table, layout, size_class,
                                               anchor);
}

/* Common same-owner return after descriptor routing established the exact
 * class, anchor, and object start. */
static inline void nalloc_active_slab_return_local_unchecked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, uintptr_t address) {
  if (!nalloc_active_slab_return_prepared_unchecked(table, layout, size_class,
                                                    anchor, address)) {
    nalloc_active_slab_return_nonactive_unchecked(table, layout, size_class,
                                                  anchor, address);
  }
}

/* Test/untrusted allocation boundary in a separate archive object. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_allocate_checked(
    const nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, nalloc_class_id size_class, uintptr_t *address);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_return_local_checked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, uintptr_t address);

/* Diagnostic/test oracle in its own archive object; production active policy
 * does not reference or link it. Scans at most eight owner-local chunks and
 * returns the densest dense and sparse partial slabs plus the first empty slab.
 * Output remains unchanged on corruption. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_candidates_scan(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id excluded,
    const nalloc_slab_density_policy *policy,
    nalloc_active_slab_candidates *candidates);

/* Owner-only metadata polling visits at most page_budget page descriptors,
 * acquire-drains pending slab returns, and updates candidate chains. The
 * cursor is compact owner policy; remote free remains one RMW. Successful
 * drains before a later corrupt page are conservative and are not rolled back.
 */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_active_slab_poll_remote(
    nalloc_active_slab_table *table, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, uint16_t page_budget);

/* Reuses a valid non-full active slab. Owner-local transitions maintain a
 * complete compact-ID candidate chain; refill density-sorts that chain when
 * needed and consumes ordered heads in O(1). Otherwise it creates a slab from
 * the populated owner arena and publishes only after first allocation. */
/* Fully checked refill adapter in the same separate archive object. */
NALLOC_NOINLINE NALLOC_COLD nalloc_slab_result nalloc_active_slab_allocate_slow(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_slab_density_policy *policy, uintptr_t *address);
/* Refill after the registered owner, class, table, arena, and policy were
 * validated by the allocation dispatcher. */
NALLOC_NOINLINE nalloc_slab_result nalloc_active_slab_allocate_refill_unchecked(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_slab_density_policy *policy, uintptr_t *address);

/* Retires only the selected empty slab. Cold retirement unlinks an arbitrary
 * candidate directly, preserving the complete chain without reconstruction. */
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
