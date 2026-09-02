#ifndef NALLOC_INTERNAL_BITMAP_H
#define NALLOC_INTERNAL_BITMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus)
#include <stdatomic.h>
#endif

#include "nalloc/internal/base.h"
#include "nalloc/internal/bits.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_BITMAP_WORD_BITS UINT16_C(64)
#define NALLOC_BITMAP_MAX_WORDS UINT8_C(4)
#define NALLOC_BITMAP_MAX_SLOTS UINT16_C(256)
#define NALLOC_BITMAP_STORAGE_WORDS UINT8_C(8)
#define NALLOC_BITMAP_STORAGE_SLOTS UINT16_C(512)
#define NALLOC_BITMAP_SLOT_CACHE_CAPACITY UINT8_C(21)
#define NALLOC_BITMAP_CONTIGUOUS_MIN_SLOTS UINT8_C(4)
#define NALLOC_BITMAP_POLICY_PADDING_BYTES UINT8_C(4)

typedef struct {
  NALLOC_ALIGNAS(64) uint64_t free_words[NALLOC_BITMAP_MAX_WORDS];
  uint16_t slot_count;
  uint8_t word_count;
  uint8_t nonempty_word_mask;
  uint8_t cached_count;
  uint8_t cached_slots[NALLOC_BITMAP_SLOT_CACHE_CAPACITY];
  uint8_t first_contiguous_slot;
  uint8_t contiguous_slot_count;
  uint8_t padding[NALLOC_BITMAP_POLICY_PADDING_BYTES];
} nalloc_local_bitmap;

#if defined(__cplusplus)
typedef struct nalloc_remote_bitmap nalloc_remote_bitmap;
#else
typedef _Atomic uint64_t nalloc_atomic_bitmap_word;

typedef struct nalloc_remote_bitmap {
  NALLOC_ALIGNAS(64)
  nalloc_atomic_bitmap_word returned_words[NALLOC_BITMAP_STORAGE_WORDS];
} nalloc_remote_bitmap;
#endif

typedef struct {
  uint64_t returned_words[NALLOC_BITMAP_MAX_WORDS];
  uint16_t returned_count;
  bool overlap_with_local;
} nalloc_bitmap_drain_result;

typedef struct {
  uint16_t available;
  uint16_t remote_pending;
  uint16_t live;
} nalloc_bitmap_snapshot;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_local_bitmap) == NALLOC_CACHE_LINE_BYTES);
static_assert(alignof(nalloc_local_bitmap) == NALLOC_CACHE_LINE_BYTES);
static_assert(sizeof(nalloc_bitmap_snapshot) == 6U);
#else
_Static_assert(sizeof(nalloc_local_bitmap) == NALLOC_CACHE_LINE_BYTES,
               "local bitmap must occupy one cache line");
_Static_assert(_Alignof(nalloc_local_bitmap) == NALLOC_CACHE_LINE_BYTES,
               "local bitmap must be cache-line aligned");
_Static_assert(sizeof(nalloc_remote_bitmap) == NALLOC_CACHE_LINE_BYTES,
               "remote bitmap must occupy one cache line");
_Static_assert(_Alignof(nalloc_remote_bitmap) == NALLOC_CACHE_LINE_BYTES,
               "remote bitmap must be cache-line aligned");
_Static_assert(sizeof(nalloc_atomic_bitmap_word) == sizeof(uint64_t),
               "atomic bitmap words must remain compact");
_Static_assert(sizeof(nalloc_bitmap_snapshot) == 6U,
               "derived bitmap snapshots remain compact");
#endif

static inline uint8_t nalloc_bitmap_word_count(uint16_t slot_count) {
  return (uint8_t)((slot_count + NALLOC_BITMAP_WORD_BITS - UINT16_C(1)) /
                   NALLOC_BITMAP_WORD_BITS);
}

// Shape-derived count and index deliberately use their compact storage types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
static inline uint64_t nalloc_bitmap_valid_word(uint16_t slot_count,
                                                uint8_t word_index) {
  const uint16_t first_slot =
      (uint16_t)((uint16_t)word_index * NALLOC_BITMAP_WORD_BITS);
  if (first_slot >= slot_count) {
    return UINT64_C(0);
  }
  const uint16_t remaining = (uint16_t)(slot_count - first_slot);
  return nalloc_u64_low_bits((unsigned int)remaining);
}

/* Representation-neutral slot bit used by fixed and variable slabs. */
static inline void nalloc_bitmap_return_word(uint64_t *words, uint16_t slot) {
  words[slot / NALLOC_BITMAP_WORD_BITS] |= UINT64_C(1)
                                           << (slot % NALLOC_BITMAP_WORD_BITS);
}

bool nalloc_local_bitmap_initialize(nalloc_local_bitmap *bitmap,
                                    uint16_t slot_count,
                                    bool initially_available);

/* Publishes one bounded owner-only contiguous sequence or fragmented ID batch
 * after consumable-slot exhaustion. A false result is the backing-bitmap
 * exhaustion signal. */
NALLOC_NOINLINE bool
nalloc_local_bitmap_allocate_transition(nalloc_local_bitmap *bitmap,
                                        nalloc_slot_id *slot);

/* Fast local operations require a canonical bitmap and valid arguments. The
 * owner consumes cached IDs or one contiguous sequence without reading the
 * backing bitmap. */
static inline bool nalloc_local_bitmap_take_slot(nalloc_local_bitmap *bitmap,
                                                 nalloc_slot_id *slot) {
  const uint8_t count = bitmap->cached_count;
  if (NALLOC_LIKELY(count != 0U)) {
    const uint8_t next = (uint8_t)(count - UINT8_C(1));
    bitmap->cached_count = next;
    *slot = nalloc_slot_id_make(bitmap->cached_slots[next]);
    return true;
  }
  const uint8_t contiguous = bitmap->contiguous_slot_count;
  if (!NALLOC_LIKELY(contiguous != 0U)) {
    return false;
  }
  *slot = nalloc_slot_id_make(bitmap->first_contiguous_slot);
  bitmap->first_contiguous_slot =
      (uint8_t)(bitmap->first_contiguous_slot + UINT8_C(1));
  bitmap->contiguous_slot_count = (uint8_t)(contiguous - UINT8_C(1));
  return true;
}

static inline bool nalloc_local_bitmap_allocate(nalloc_local_bitmap *bitmap,
                                                nalloc_slot_id *slot) {
  if (NALLOC_LIKELY(nalloc_local_bitmap_take_slot(bitmap, slot))) {
    return true;
  }
  return nalloc_local_bitmap_allocate_transition(bitmap, slot);
}

static inline void nalloc_local_bitmap_return(nalloc_local_bitmap *bitmap,
                                              nalloc_slot_id slot) {
  const uint8_t count = bitmap->cached_count;
  if (NALLOC_LIKELY(count < NALLOC_BITMAP_SLOT_CACHE_CAPACITY)) {
    bitmap->cached_slots[count] = (uint8_t)slot.value;
    bitmap->cached_count = (uint8_t)(count + UINT8_C(1));
    return;
  }
  const uint8_t word_index = (uint8_t)(slot.value / NALLOC_BITMAP_WORD_BITS);
  const uint64_t prior = bitmap->free_words[word_index];
  bitmap->free_words[word_index] =
      prior | (UINT64_C(1) << (slot.value % NALLOC_BITMAP_WORD_BITS));
  if (NALLOC_LIKELY(prior != 0U)) {
    return;
  }
  bitmap->nonempty_word_mask |= (uint8_t)(UINT8_C(1) << word_index);
}

static inline uint16_t
nalloc_local_bitmap_available(const nalloc_local_bitmap *bitmap) {
  uint16_t available = bitmap->cached_count;
  available = (uint16_t)(available + bitmap->contiguous_slot_count);
  for (uint8_t word_index = 0U; word_index < bitmap->word_count; ++word_index) {
    available = (uint16_t)(available + nalloc_u64_population_count(
                                           bitmap->free_words[word_index]));
  }
  return available;
}

static inline bool
nalloc_local_bitmap_has_available(const nalloc_local_bitmap *bitmap) {
  return bitmap->cached_count != 0U || bitmap->contiguous_slot_count != 0U ||
         bitmap->nonempty_word_mask != 0U;
}

/* The caller established that every slot is owner-locally available and the
 * shape fits one bitmap word. Re-expressing that state as one ascending
 * sequence changes no allocation state and makes the next epoch consume slots
 * in address order. */
static inline void
nalloc_local_bitmap_set_all_available_contiguous(nalloc_local_bitmap *bitmap) {
  bitmap->free_words[0] = UINT64_C(0);
  bitmap->nonempty_word_mask = 0U;
  bitmap->cached_count = 0U;
  bitmap->first_contiguous_slot = 0U;
  bitmap->contiguous_slot_count = (uint8_t)bitmap->slot_count;
}

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_local_bitmap_try_return(nalloc_local_bitmap *bitmap,
                               nalloc_slot_id slot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_local_bitmap_is_canonical(const nalloc_local_bitmap *bitmap);
NALLOC_NOINLINE NALLOC_COLD uint16_t
nalloc_local_bitmap_available_if_valid(const nalloc_local_bitmap *bitmap);

void nalloc_remote_bitmap_initialize(nalloc_remote_bitmap *bitmap);

/*
 * Fast return requires a slot below 256 and performs exactly one release RMW.
 */
#if !defined(__cplusplus)
static inline void
nalloc_remote_bitmap_return_inline(nalloc_remote_bitmap *bitmap,
                                   nalloc_slot_id slot) {
  const uint8_t word_index = (uint8_t)(slot.value / NALLOC_BITMAP_WORD_BITS);
  const uint64_t bit = UINT64_C(1) << (slot.value % NALLOC_BITMAP_WORD_BITS);
  (void)atomic_fetch_or_explicit(&bitmap->returned_words[word_index], bit,
                                 memory_order_release);
}
static inline uint64_t
nalloc_remote_bitmap_return_slot_inline(nalloc_remote_bitmap *bitmap,
                                        uint16_t slot) {
  const uint8_t word_index = (uint8_t)(slot / NALLOC_BITMAP_WORD_BITS);
  const uint64_t bit = UINT64_C(1) << (slot % NALLOC_BITMAP_WORD_BITS);
  return atomic_fetch_or_explicit(&bitmap->returned_words[word_index], bit,
                                  memory_order_release);
}
static inline uint64_t
nalloc_remote_bitmap_take_word(nalloc_remote_bitmap *bitmap,
                               uint8_t word_index) {
  return atomic_exchange_explicit(&bitmap->returned_words[word_index],
                                  UINT64_C(0), memory_order_acquire);
}
/* The relaxed load is advisory. A zero observation leaves a racing or stale
 * release OR in the authoritative word for the next drain. A nonzero
 * observation still uses acquire exchange to detach and synchronize returns. */
static inline uint64_t
nalloc_remote_bitmap_take_word_if_pending(nalloc_remote_bitmap *bitmap,
                                          uint8_t word_index) {
  if (atomic_load_explicit(&bitmap->returned_words[word_index],
                           memory_order_relaxed) == 0U) {
    return UINT64_C(0);
  }
  return nalloc_remote_bitmap_take_word(bitmap, word_index);
}
static inline uint64_t
nalloc_remote_bitmap_load_word(const nalloc_remote_bitmap *bitmap,
                               uint8_t word_index) {
  return atomic_load_explicit(&bitmap->returned_words[word_index],
                              memory_order_relaxed);
}
#endif
void nalloc_remote_bitmap_return(nalloc_remote_bitmap *bitmap,
                                 nalloc_slot_id slot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_remote_bitmap_try_return(nalloc_remote_bitmap *bitmap,
                                uint16_t slot_count, nalloc_slot_id slot);

/* The owner alone drains and mutates the local bitmap. */
void nalloc_remote_bitmap_drain(nalloc_local_bitmap *local,
                                nalloc_remote_bitmap *remote);
/* The caller established canonical local shape and valid output at its
 * boundary. This acquire-drains once and reports duplicate overlap without
 * repeating structural validation. */
void nalloc_remote_bitmap_drain_report(nalloc_local_bitmap *local,
                                       nalloc_remote_bitmap *remote,
                                       nalloc_bitmap_drain_result *report);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_remote_bitmap_try_drain(nalloc_local_bitmap *local,
                               nalloc_remote_bitmap *remote,
                               nalloc_bitmap_drain_result *result);

NALLOC_NOINLINE NALLOC_COLD uint16_t nalloc_remote_bitmap_pending(
    const nalloc_remote_bitmap *bitmap, uint8_t word_count);
/* Non-mutating exact inspection requires owner quiescence. Remote words are
 * still atomic so a diagnostic weak snapshot cannot create a data race; an
 * overlap or out-of-shape remote bit is rejected. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_bitmap_try_snapshot(const nalloc_local_bitmap *local,
                           const nalloc_remote_bitmap *remote,
                           nalloc_bitmap_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_remote_bitmap_atomics_are_lock_free(const nalloc_remote_bitmap *bitmap);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
