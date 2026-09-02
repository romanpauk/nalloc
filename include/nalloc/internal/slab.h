#ifndef NALLOC_INTERNAL_SLAB_H
#define NALLOC_INTERNAL_SLAB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/atomic_slot_claim.h"
#include "nalloc/internal/bitmap.h"
#include "nalloc/internal/geometry.h"
#include "nalloc/internal/slab_cursor.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_SLAB_MAX_SLOTS UINT16_C(512)
#define NALLOC_SLAB_WORDS UINT8_C(8)
#define NALLOC_SLAB_SHAPE_CONTIGUOUS UINT8_C(0)

/* Immutable while any allocation-start route can select this slab. Slot IDs
 * are page IDs for medium and may be page-based extent IDs for later users. */
typedef struct {
  NALLOC_ALIGNAS(8) nalloc_page_id anchor;
  nalloc_owner_token owner;
  uint32_t generation;
  uint16_t slot_count;
  uint8_t flags;
  uint8_t reserved8;
  uint64_t reserved[2];
} nalloc_slab_head;

typedef struct {
  NALLOC_ALIGNAS(64) uint64_t returned_words[NALLOC_SLAB_WORDS];
} nalloc_slab_local_returns;

typedef nalloc_remote_bitmap nalloc_slab_remote_returns;
#if !defined(__cplusplus)
typedef nalloc_atomic_bitmap_word nalloc_slab_atomic_word;
#endif

typedef struct {
  bool overlap;
  bool out_of_shape;
} nalloc_slab_drain_summary;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_slab_head) == 32U);
static_assert(alignof(nalloc_slab_head) == 8U);
static_assert(sizeof(nalloc_slab_cursor) == 8U);
static_assert(sizeof(nalloc_slab_local_returns) == NALLOC_CACHE_LINE_BYTES);
static_assert(alignof(nalloc_slab_local_returns) == NALLOC_CACHE_LINE_BYTES);
static_assert(sizeof(nalloc_slab_drain_summary) == 2U);
#else
_Static_assert(sizeof(nalloc_slab_head) == 32U,
               "slab heads fit the allocation-head plane");
_Static_assert(_Alignof(nalloc_slab_head) == sizeof(uint64_t),
               "slab heads remain densely arrayable");
_Static_assert(sizeof(nalloc_slab_cursor) == 8U,
               "slabs reuse the compact slot cursor");
_Static_assert(sizeof(nalloc_slab_local_returns) == NALLOC_CACHE_LINE_BYTES,
               "local returned starts occupy one owner-only line");
_Static_assert(_Alignof(nalloc_slab_local_returns) == NALLOC_CACHE_LINE_BYTES,
               "local returned starts remain cache-line aligned");
_Static_assert(sizeof(nalloc_slab_remote_returns) == NALLOC_CACHE_LINE_BYTES,
               "remote returned starts occupy one isolated line");
_Static_assert(_Alignof(nalloc_slab_remote_returns) == NALLOC_CACHE_LINE_BYTES,
               "remote returned starts remain cache-line aligned");
_Static_assert(sizeof(nalloc_slab_atomic_word) == sizeof(uint64_t),
               "remote returned-start atomics remain compact");
_Static_assert(sizeof(nalloc_slab_drain_summary) == 2U,
               "drain validation evidence remains compact");
#endif

NALLOC_NOINLINE NALLOC_COLD bool nalloc_slab_initialize_private(
    nalloc_page_id anchor, nalloc_owner_token owner, uint32_t generation,
    uint16_t slot_count, uint8_t flags, nalloc_slab_head *head,
    nalloc_slab_local_returns *local, nalloc_slab_remote_returns *remote);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_head_is_canonical(const nalloc_geometry *geometry,
                              const nalloc_slab_head *head);
/* The transition established nonzero slot_count <= 512 and bounded one-past
 * ID arithmetic. False is the sole active-epoch exhaustion signal. */
static NALLOC_ALWAYS_INLINE bool
nalloc_slab_take_slots(nalloc_slab_cursor *cursor, uint16_t slot_count,
                       nalloc_page_id *first) {
  return nalloc_slab_cursor_take(cursor, slot_count, first);
}

/* A valid owner-local variable allocation may restore the cursor when it is
 * exactly the most recently consumed slot range. The head bounds exclude an
 * adjacent slab; the transition guarantees available + slot_count <= 512. */
static NALLOC_ALWAYS_INLINE bool
nalloc_slab_restore_last(nalloc_slab_cursor *cursor, nalloc_page_id slab_anchor,
                         uint16_t slab_slot_count, nalloc_page_id first,
                         uint32_t slot_count) {
  return nalloc_slab_cursor_restore_last(cursor, slab_anchor, slab_slot_count,
                                         first, slot_count);
}

/* Fixed-slot specialization used by small slabs. It preserves the compact
 * ID/contiguous-slot state instead of imposing a range cursor per class. */
static NALLOC_ALWAYS_INLINE bool
nalloc_slab_take_slot(nalloc_local_bitmap *local, nalloc_slot_id *slot) {
  return nalloc_local_bitmap_take_slot(local, slot);
}

static inline void nalloc_slab_return_slot_local(nalloc_local_bitmap *local,
                                                 nalloc_slot_id slot) {
  nalloc_local_bitmap_return(local, slot);
}

static inline void nalloc_slab_return_local(nalloc_slab_local_returns *local,
                                            uint16_t start_slot) {
  nalloc_bitmap_return_word(local->returned_words, start_slot);
}

#if !defined(__cplusplus)
/* Valid live remote-return contract: one release RMW on the isolated line. */
static inline void
nalloc_slab_return_remote_inline(nalloc_slab_remote_returns *remote,
                                 uint16_t start_slot) {
  (void)nalloc_remote_bitmap_return_slot_inline(remote, start_slot);
}

static inline void
nalloc_slab_return_slot_remote_inline(nalloc_remote_bitmap *remote,
                                      nalloc_slot_id slot) {
  (void)nalloc_remote_bitmap_return_slot_inline(remote, slot.value);
}

/* Shared fixed-stride specialization used by extent-class slabs. Its atomic
 * claim protocol is intentionally distinct from owner-local consumption. */
static inline bool nalloc_slab_claim_shared_slot(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot_count,
    uint8_t word_count, uint16_t start_slot, uint32_t mapped_base,
    uint32_t mapped_stride, uint32_t *mapped_value) {
  return nalloc_atomic_slot_claim_try_mapped(
      available_words, nonempty_word_mask, slot_count, word_count, start_slot,
      mapped_base, mapped_stride, mapped_value);
}

static inline bool nalloc_slab_claim_shared_slot_exact(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot) {
  return nalloc_atomic_slot_claim_try_exact(available_words, nonempty_word_mask,
                                            slot);
}
#endif

void nalloc_slab_return_remote(nalloc_slab_remote_returns *remote,
                               uint16_t start_slot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_try_return_local(nalloc_slab_local_returns *local,
                             uint16_t slot_count, uint16_t start_slot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_try_return_remote(nalloc_slab_remote_returns *remote,
                              uint16_t slot_count, uint16_t start_slot);

/* A relaxed zero observation only defers remote work. Release remote ORs taken
 * by a nonzero acquire exchange synchronize with that detach. Atomic
 * modification order leaves a racing return in this result or in the next
 * remote word. The owner alone clears local words. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_try_drain(nalloc_slab_local_returns *local,
                      nalloc_slab_remote_returns *remote, uint16_t slot_count,
                      uint64_t *returned_words,
                      nalloc_slab_drain_summary *summary);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_try_returns_snapshot(const nalloc_slab_local_returns *local,
                                 const nalloc_slab_remote_returns *remote,
                                 uint16_t slot_count, uint64_t *returned_words,
                                 nalloc_slab_drain_summary *summary);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_returned_words_are_empty(const uint64_t *returned_words);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
