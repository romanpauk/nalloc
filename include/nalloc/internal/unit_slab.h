#ifndef NALLOC_INTERNAL_UNIT_SLAB_H
#define NALLOC_INTERNAL_UNIT_SLAB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/atomic_slot_claim.h"
#include "nalloc/internal/bitmap.h"
#include "nalloc/internal/geometry.h"
#include "nalloc/internal/prepared_run.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_UNIT_SLAB_MAX_CELLS UINT16_C(512)
#define NALLOC_UNIT_SLAB_WORDS UINT8_C(8)
#define NALLOC_UNIT_SLAB_SHAPE_VARIABLE UINT8_C(0)

/* Immutable while any allocation-start route can select this slab. Cell IDs
 * are page IDs for medium and may be page-based extent IDs for later users. */
typedef struct {
  NALLOC_ALIGNAS(8) nalloc_page_id anchor;
  nalloc_owner_token owner;
  uint32_t generation;
  uint16_t cell_count;
  uint8_t flags;
  uint8_t reserved8;
  uint64_t reserved[2];
} nalloc_unit_slab_head;

typedef nalloc_prepared_run nalloc_unit_slab_active;

typedef struct {
  NALLOC_ALIGNAS(64) uint64_t returned_words[NALLOC_UNIT_SLAB_WORDS];
} nalloc_unit_slab_local_returns;

typedef nalloc_remote_bitmap nalloc_unit_slab_remote_returns;
#if !defined(__cplusplus)
typedef nalloc_atomic_bitmap_word nalloc_unit_slab_atomic_word;
#endif

typedef struct {
  bool overlap;
  bool out_of_shape;
} nalloc_unit_slab_drain_summary;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_unit_slab_head) == 32U);
static_assert(alignof(nalloc_unit_slab_head) == 8U);
static_assert(sizeof(nalloc_unit_slab_active) == 8U);
static_assert(sizeof(nalloc_unit_slab_local_returns) ==
              NALLOC_CACHE_LINE_BYTES);
static_assert(alignof(nalloc_unit_slab_local_returns) ==
              NALLOC_CACHE_LINE_BYTES);
static_assert(sizeof(nalloc_unit_slab_drain_summary) == 2U);
#else
_Static_assert(sizeof(nalloc_unit_slab_head) == 32U,
               "unit-slab heads fit the allocation-head plane");
_Static_assert(_Alignof(nalloc_unit_slab_head) == sizeof(uint64_t),
               "unit-slab heads remain densely arrayable");
_Static_assert(sizeof(nalloc_unit_slab_active) == 8U,
               "unit slabs reuse the compact prepared-run state");
_Static_assert(sizeof(nalloc_unit_slab_local_returns) ==
                   NALLOC_CACHE_LINE_BYTES,
               "local returned starts occupy one owner-only line");
_Static_assert(_Alignof(nalloc_unit_slab_local_returns) ==
                   NALLOC_CACHE_LINE_BYTES,
               "local returned starts remain cache-line aligned");
_Static_assert(sizeof(nalloc_unit_slab_remote_returns) ==
                   NALLOC_CACHE_LINE_BYTES,
               "remote returned starts occupy one isolated line");
_Static_assert(_Alignof(nalloc_unit_slab_remote_returns) ==
                   NALLOC_CACHE_LINE_BYTES,
               "remote returned starts remain cache-line aligned");
_Static_assert(sizeof(nalloc_unit_slab_atomic_word) == sizeof(uint64_t),
               "remote returned-start atomics remain compact");
_Static_assert(sizeof(nalloc_unit_slab_drain_summary) == 2U,
               "drain validation evidence remains compact");
#endif

NALLOC_NOINLINE NALLOC_COLD bool nalloc_unit_slab_initialize_private(
    nalloc_page_id anchor, nalloc_owner_token owner, uint32_t generation,
    uint16_t cell_count, uint8_t flags, nalloc_unit_slab_head *head,
    nalloc_unit_slab_local_returns *local,
    nalloc_unit_slab_remote_returns *remote);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_unit_slab_head_is_canonical(const nalloc_geometry *geometry,
                                   const nalloc_unit_slab_head *head);
/* Preparation established nonzero count <= 512 and bounded one-past ID
 * arithmetic. False is the sole prepared-epoch exhaustion signal. */
static NALLOC_ALWAYS_INLINE bool
nalloc_unit_slab_consume_unchecked(nalloc_unit_slab_active *active,
                                   uint16_t count, nalloc_page_id *first) {
  return nalloc_prepared_run_consume_unchecked(active, count, first);
}

/* A valid owner-local variable allocation may rewind the prepared cursor when
 * it is exactly the most recently consumed run. The head bounds exclude an
 * adjacent slab; preparation guarantees remaining + count <= 512. */
static NALLOC_ALWAYS_INLINE bool nalloc_unit_slab_try_rewind_unchecked(
    nalloc_unit_slab_active *active, nalloc_page_id slab_anchor,
    uint16_t slab_cell_count, nalloc_page_id first, uint32_t count) {
  return nalloc_prepared_run_try_rewind_unchecked(
      active, slab_anchor, slab_cell_count, first, count);
}

/* Fixed-cell specialization used by small slabs. It preserves the compact
 * prepared-slot batch instead of imposing a range cursor per size class. */
static NALLOC_ALWAYS_INLINE bool
nalloc_unit_slab_consume_fixed_unchecked(nalloc_local_bitmap *local,
                                         nalloc_slot_id *cell) {
  return nalloc_local_bitmap_allocate_prepared(local, cell);
}

static inline void
nalloc_unit_slab_return_fixed_local_unchecked(nalloc_local_bitmap *local,
                                              nalloc_slot_id cell) {
  nalloc_local_bitmap_return(local, cell);
}

static inline void
nalloc_unit_slab_return_local_unchecked(nalloc_unit_slab_local_returns *local,
                                        uint16_t start_cell) {
  nalloc_bitmap_return_word_unchecked(local->returned_words, start_cell);
}

#if !defined(__cplusplus)
/* Valid live remote-return contract: one release RMW on the isolated line. */
static inline void nalloc_unit_slab_return_remote_unchecked_inline(
    nalloc_unit_slab_remote_returns *remote, uint16_t start_cell) {
  (void)nalloc_remote_bitmap_return_cell_unchecked_inline(remote, start_cell);
}

static inline void nalloc_unit_slab_return_fixed_remote_unchecked_inline(
    nalloc_remote_bitmap *remote, nalloc_slot_id cell) {
  (void)nalloc_remote_bitmap_return_cell_unchecked_inline(remote, cell.value);
}

/* Shared fixed-stride specialization used by large-zone slabs. Its atomic
 * claim protocol is intentionally distinct from owner-local consumption. */
static inline bool nalloc_unit_slab_claim_shared_fixed_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t cell_count,
    uint8_t word_count, uint16_t start_cell, uint32_t mapped_base,
    uint32_t mapped_stride, uint32_t *mapped_value) {
  return nalloc_atomic_slot_claim_try_mapped_unchecked(
      available_words, nonempty_word_mask, cell_count, word_count, start_cell,
      mapped_base, mapped_stride, mapped_value);
}

static inline bool nalloc_unit_slab_claim_shared_fixed_exact_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t cell) {
  return nalloc_atomic_slot_claim_try_exact_unchecked(available_words,
                                                      nonempty_word_mask, cell);
}
#endif

void nalloc_unit_slab_return_remote_unchecked(
    nalloc_unit_slab_remote_returns *remote, uint16_t start_cell);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_unit_slab_return_local_checked(nalloc_unit_slab_local_returns *local,
                                      uint16_t cell_count, uint16_t start_cell);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_unit_slab_return_remote_checked(nalloc_unit_slab_remote_returns *remote,
                                       uint16_t cell_count,
                                       uint16_t start_cell);

/* A relaxed zero observation only defers remote work. Release remote ORs taken
 * by a nonzero acquire exchange synchronize with that detach. Atomic
 * modification order leaves a racing return in this result or in the next
 * remote word. The owner alone clears local words. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_unit_slab_drain_checked(nalloc_unit_slab_local_returns *local,
                               nalloc_unit_slab_remote_returns *remote,
                               uint16_t cell_count, uint64_t *returned_words,
                               nalloc_unit_slab_drain_summary *summary);

NALLOC_NOINLINE NALLOC_COLD bool nalloc_unit_slab_returns_snapshot_checked(
    const nalloc_unit_slab_local_returns *local,
    const nalloc_unit_slab_remote_returns *remote, uint16_t cell_count,
    uint64_t *returned_words, nalloc_unit_slab_drain_summary *summary);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_unit_slab_returned_words_are_empty(const uint64_t *returned_words);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
