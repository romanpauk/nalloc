#ifndef NALLOC_INTERNAL_EXTENT_CLASS_H
#define NALLOC_INTERNAL_EXTENT_CLASS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/bits.h"
#include "nalloc/internal/generated/extent_classes.h"
#include "nalloc/internal/id.h"
#include "nalloc/internal/slab.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_EXTENT_CLASS_GROUP_CAPACITY NALLOC_ATOMIC_SLOT_CLAIM_CAPACITY
#define NALLOC_EXTENT_CLASS_GROUP_WORDS NALLOC_ATOMIC_SLOT_CLAIM_WORDS
#define NALLOC_EXTENT_CLASS_GROUP_BYTES ((size_t)UINT32_C(64))
#define NALLOC_EXTENT_PAGE_ID_CHUNK_LIMIT                                      \
  (UINT32_C(1) << (UINT32_C(32) - NALLOC_CHUNK_PAGE_SHIFT))

typedef struct {
  uint32_t usable_pages;
  uint16_t stride_chunks;
  uint16_t reserved;
} nalloc_extent_class_record;

extern const nalloc_extent_class_record
    nalloc_extent_class_records[NALLOC_EXTENT_CLASS_COUNT];

#if defined(__cplusplus)
typedef struct nalloc_extent_class_group nalloc_extent_class_group;
#else
typedef struct nalloc_extent_class_group {
  NALLOC_ALIGNAS(64)
  nalloc_atomic_slot_claim_word
      available_words[NALLOC_EXTENT_CLASS_GROUP_WORDS];
  nalloc_atomic_slot_claim_summary nonempty_word_mask;
  nalloc_chunk_id first_chunk;
  uint16_t extent_count;
  uint16_t stride_chunks;
  nalloc_extent_class_id extent_class;
  uint8_t word_count;
  uint16_t reserved;
  nalloc_atomic_slot_claim_summary searched;
  uint8_t padding[12];
} nalloc_extent_class_group;

_Static_assert(sizeof(nalloc_extent_class_record) ==
                   NALLOC_EXTENT_CLASS_RECORD_BYTES,
               "extent-class records must remain compact");
_Static_assert(sizeof(nalloc_extent_class_group) ==
                   NALLOC_EXTENT_CLASS_GROUP_BYTES,
               "extent-class groups must occupy one cache line");
_Static_assert(_Alignof(nalloc_extent_class_group) == NALLOC_CACHE_LINE_BYTES,
               "extent-class groups must be cache-line aligned");
#endif

typedef struct {
  uint64_t available_words[NALLOC_EXTENT_CLASS_GROUP_WORDS];
  nalloc_chunk_id first_chunk;
  uint16_t extent_count;
  uint16_t available_count;
  uint16_t stride_chunks;
  uint32_t nonempty_word_mask;
  nalloc_extent_class_id extent_class;
  uint8_t word_count;
  uint8_t searched;
} nalloc_extent_class_snapshot;

static inline const nalloc_extent_class_record *
nalloc_extent_class_record_for(nalloc_extent_class_id extent_class) {
  return &nalloc_extent_class_records[extent_class.value];
}

static inline size_t
nalloc_extent_class_usable_bytes(const nalloc_extent_class_record *record) {
  return (size_t)record->usable_pages * (size_t)NALLOC_EXTENT_PAGE_BYTES;
}

static inline size_t
nalloc_extent_class_stride_bytes(const nalloc_extent_class_record *record) {
  return (size_t)record->stride_chunks * (size_t)NALLOC_EXTENT_CHUNK_PAGES *
         (size_t)NALLOC_EXTENT_PAGE_BYTES;
}

/* Requires 0 < size <= the generated maximum. Generated capacities alternate
 * 1.5x and 2x within each power-of-two octave, beginning at 64 pages. */
static NALLOC_ALWAYS_INLINE nalloc_extent_class_id
nalloc_extent_class_map_size(size_t size) {
  const size_t page_count = ((size - 1U) >> NALLOC_EXTENT_PAGE_SHIFT) + 1U;
  const size_t minimum_pages =
      NALLOC_EXTENT_CLASS_MIN_BYTES >> NALLOC_EXTENT_PAGE_SHIFT;
  if (page_count <= minimum_pages) {
    return nalloc_extent_class_id_make(0U);
  }
  const unsigned int exponent = nalloc_size_floor_log2(page_count - 1U);
  const unsigned int minimum_exponent = nalloc_size_floor_log2(minimum_pages);
  const size_t lower = (size_t)1U << exponent;
  const uint8_t upper_half = (uint8_t)(page_count > lower + (lower >> 1U));
  return nalloc_extent_class_id_make(
      (uint8_t)((exponent - minimum_exponent) * 2U + 1U + upper_half));
}

/* Requires nonzero size, power-of-two alignment, and both values within the
 * generated extent ceiling. The returned invalid ID is the only no-extent-class
 * signal. Classification is deterministic table arithmetic and performs no
 * structural validation. */
static inline nalloc_extent_class_id nalloc_extent_class_map(size_t size,
                                                             size_t alignment) {
  const nalloc_extent_class_id first = nalloc_extent_class_map_size(size);
  const size_t chunk_bytes =
      (size_t)NALLOC_EXTENT_CHUNK_PAGES * NALLOC_EXTENT_PAGE_BYTES;
  if (alignment <= chunk_bytes) {
    return first;
  }
  for (uint8_t index = first.value; index < NALLOC_EXTENT_CLASS_COUNT;
       ++index) {
    const nalloc_extent_class_record *const record =
        nalloc_extent_class_record_for(nalloc_extent_class_id_make(index));
    if (nalloc_extent_class_usable_bytes(record) >= size &&
        nalloc_extent_class_stride_bytes(record) % alignment == 0U) {
      return nalloc_extent_class_id_make(index);
    }
  }
  return nalloc_extent_class_id_invalid();
}

NALLOC_NOINLINE NALLOC_COLD const nalloc_extent_class_record *
nalloc_extent_class_try_record(nalloc_extent_class_id extent_class);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_class_record_is_canonical(
    nalloc_extent_class_id extent_class,
    const nalloc_extent_class_record *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_class_try_map(size_t size, size_t alignment,
                            nalloc_extent_class_id *extent_class);

/* Initialization is exclusive. One authoritative bit claims one complete
 * equal-stride extent; no partial multiword run is ever published. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_class_group_initialize(
    nalloc_extent_class_group *group, nalloc_extent_class_id extent_class,
    nalloc_chunk_id first_chunk, uint16_t extent_count);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_class_group_try_claim(
    nalloc_extent_class_group *group, nalloc_extent_id start_extent,
    nalloc_extent_id *claimed_extent, nalloc_page_id *anchor_page);
/* Exact acquire claim used by cold transactions that already chose an extent.
 * A successful claim returns its deterministic chunk-aligned anchor. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_class_group_try_claim_extent(nalloc_extent_class_group *group,
                                           nalloc_extent_id extent,
                                           nalloc_page_id *anchor_page);
/* first_extent is already claimed by this transaction. Claims only its bounded
 * following prefix and stops at the first unavailable or group-end slot. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_class_group_claim_following(
    nalloc_extent_class_group *group, nalloc_extent_id first_extent,
    uint16_t requested_count, uint16_t *claimed_count);
/* Publishes prior descriptor/head retirement before the extent becomes
 * claimable again. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_class_try_group_release(nalloc_extent_class_group *group,
                                      nalloc_page_id anchor_page);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_class_group_extent_for_anchor(
    const nalloc_extent_class_group *group, nalloc_page_id anchor_page,
    nalloc_extent_id *extent);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_class_group_snapshot_read(const nalloc_extent_class_group *group,
                                        nalloc_extent_class_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_class_group_is_canonical(const nalloc_extent_class_group *group);
bool nalloc_extent_class_group_atomics_are_lock_free(
    const nalloc_extent_class_group *group);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
