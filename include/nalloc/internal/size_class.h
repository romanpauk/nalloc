#ifndef NALLOC_INTERNAL_SIZE_CLASS_H
#define NALLOC_INTERNAL_SIZE_CLASS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/bitmap.h"
#include "nalloc/internal/bits.h"
#include "nalloc/internal/generated/size_classes.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint64_t final_word_mask;
  uint32_t reciprocal;
  uint16_t size_units;
  uint8_t slot_count_minus_one;
  uint8_t slab_pages;
} nalloc_size_class_record;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_size_class_record) ==
              NALLOC_SIZE_CLASS_RECORD_BYTES);
static_assert(NALLOC_SIZE_CLASS_COUNT <= UINT8_C(64));
static_assert(NALLOC_SIZE_CLASS_MAX_SLOTS == NALLOC_BITMAP_MAX_SLOTS);
static_assert(NALLOC_SIZE_CLASS_MIN_ALIGNMENT >= alignof(max_align_t));
#else
_Static_assert(sizeof(nalloc_size_class_record) ==
                   NALLOC_SIZE_CLASS_RECORD_BYTES,
               "size-class records must remain compact");
_Static_assert(NALLOC_SIZE_CLASS_COUNT <= UINT8_C(64),
               "class IDs must fit the descriptor field");
_Static_assert(NALLOC_SIZE_CLASS_MAX_SLOTS == NALLOC_BITMAP_MAX_SLOTS,
               "class shapes and bitmap capacity must agree");
_Static_assert(NALLOC_SIZE_CLASS_MIN_ALIGNMENT >= _Alignof(max_align_t),
               "class quantum must satisfy fundamental alignment");
#endif

extern const nalloc_size_class_record
    nalloc_size_class_records[NALLOC_SIZE_CLASS_COUNT];
extern const uint8_t nalloc_size_class_map_128[NALLOC_SIZE_CLASS_MAP_COUNT];

#define NALLOC_SIZE_CLASS_SENTINEL NALLOC_SIZE_CLASS_COUNT

/* Tiered helpers let the hottest tiny caller exclude octave arithmetic from
 * its instruction body. Each helper requires its documented generated range. */
static inline nalloc_class_id nalloc_size_class_map_tiny(size_t size) {
  return nalloc_class_id_make(
      (uint8_t)((size - 1U) >> NALLOC_SIZE_CLASS_QUANTUM_SHIFT));
}

static inline nalloc_class_id nalloc_size_class_map_larger_small(size_t size) {
  if (size <= 256U) {
    return nalloc_class_id_make((uint8_t)(4U + ((size - 1U) >> 5U)));
  }
  if (size <= 512U) {
    return nalloc_class_id_make((uint8_t)(8U + ((size - 1U) >> 6U)));
  }
  return nalloc_class_id_make(
      nalloc_size_class_map_128[(size - 1U) >>
                                NALLOC_SIZE_CLASS_MAP_GRANULARITY_SHIFT]);
}

/* Requires 1 <= size <= NALLOC_SIZE_CLASS_SMALL_LIMIT. */
static inline nalloc_class_id nalloc_size_class_map_small(size_t size) {
  return NALLOC_LIKELY(size <= NALLOC_SIZE_CLASS_TINY_LIMIT)
             ? nalloc_size_class_map_tiny(size)
             : nalloc_size_class_map_larger_small(size);
}

/* Maps zero to the first class and every nonzero request to a safe active-table
 * slot. Non-small requests select the permanently exhausted sentinel and
 * naturally enter dispatch. */
static inline nalloc_class_id nalloc_size_class_map_or_sentinel(size_t size) {
  if (NALLOC_LIKELY(size <= NALLOC_SIZE_CLASS_TINY_LIMIT)) {
    const size_t biased = size == 0U ? 0U : size - 1U;
    return nalloc_class_id_make(
        (uint8_t)(biased >> NALLOC_SIZE_CLASS_QUANTUM_SHIFT));
  }
  return size <= NALLOC_SIZE_CLASS_SMALL_LIMIT
             ? nalloc_size_class_map_larger_small(size)
             : nalloc_class_id_make(NALLOC_SIZE_CLASS_SENTINEL);
}

static inline nalloc_class_id nalloc_size_class_map(size_t size) {
  return size == 0U || size > NALLOC_SIZE_CLASS_SMALL_LIMIT
             ? nalloc_class_id_invalid()
             : nalloc_size_class_map_small(size);
}

static inline const nalloc_size_class_record *
nalloc_size_class_record_for(nalloc_class_id size_class) {
  return &nalloc_size_class_records[size_class.value];
}

/* The baseline generated shape ID equals its class ID. */
static inline uint8_t nalloc_size_class_shape_id(nalloc_class_id size_class) {
  return size_class.value;
}

static inline uint32_t
nalloc_size_class_size(const nalloc_size_class_record *record) {
  return (uint32_t)record->size_units << NALLOC_SIZE_CLASS_QUANTUM_SHIFT;
}

static inline uint16_t
nalloc_size_class_slot_count(const nalloc_size_class_record *record) {
  return (uint16_t)record->slot_count_minus_one + UINT16_C(1);
}

static inline uint8_t
nalloc_size_class_bitmap_words(const nalloc_size_class_record *record) {
  return nalloc_bitmap_word_count(nalloc_size_class_slot_count(record));
}

static inline uint32_t
nalloc_size_class_slab_bytes(const nalloc_size_class_record *record) {
  return (uint32_t)record->slab_pages << NALLOC_SIZE_CLASS_PAGE_SHIFT;
}

static inline uint32_t
nalloc_size_class_slot_from_offset(const nalloc_size_class_record *record,
                                   uint32_t offset) {
  return (uint32_t)(((uint64_t)offset * (uint64_t)record->reciprocal) >> 32U);
}

NALLOC_NOINLINE NALLOC_COLD const nalloc_size_class_record *
nalloc_size_class_try_record(nalloc_class_id size_class);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_size_class_record_is_canonical(const nalloc_size_class_record *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_size_class_try_slot(nalloc_class_id size_class, uintptr_t slab_base,
                           uintptr_t address, nalloc_slot_id *slot);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
