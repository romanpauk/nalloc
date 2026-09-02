#include "nalloc/internal/size_class.h"

const nalloc_size_class_record
    nalloc_size_class_records[NALLOC_SIZE_CLASS_COUNT] = {
#include "nalloc/internal/generated/size_class_data.inc"
};

const uint8_t nalloc_size_class_map_128[NALLOC_SIZE_CLASS_MAP_COUNT] = {
#include "nalloc/internal/generated/size_class_map.inc"
};

_Static_assert(sizeof(nalloc_size_class_records) ==
                   (size_t)NALLOC_SIZE_CLASS_COUNT *
                       NALLOC_SIZE_CLASS_RECORD_BYTES,
               "generated class table size must remain exact");
_Static_assert(sizeof(nalloc_size_class_map_128) == NALLOC_SIZE_CLASS_MAP_COUNT,
               "generated compact map size must remain exact");

const nalloc_size_class_record *
nalloc_size_class_try_record(nalloc_class_id size_class) {
  return size_class.value < NALLOC_SIZE_CLASS_COUNT
             ? nalloc_size_class_record_for(size_class)
             : NULL;
}

bool nalloc_size_class_record_is_canonical(
    const nalloc_size_class_record *record) {
  if (record == NULL || record->size_units == 0U || record->slab_pages == 0U ||
      record->slab_pages > NALLOC_SIZE_CLASS_MAX_SLAB_PAGES) {
    return false;
  }
  const uint32_t class_size = nalloc_size_class_size(record);
  const uint32_t slab_bytes = nalloc_size_class_slab_bytes(record);
  const uint16_t slot_count = nalloc_size_class_slot_count(record);
  const uint64_t useful_bytes = (uint64_t)class_size * slot_count;
  const uint64_t scale = UINT64_C(1) << 32U;
  const uint32_t expected_reciprocal =
      (uint32_t)((scale + class_size - UINT64_C(1)) / class_size);
  const uint8_t last_word =
      (uint8_t)(nalloc_size_class_bitmap_words(record) - UINT8_C(1));
  return class_size <= NALLOC_SIZE_CLASS_SMALL_LIMIT &&
         slab_bytes <= NALLOC_SIZE_CLASS_MAX_SLAB_BYTES &&
         useful_bytes <= slab_bytes &&
         record->reciprocal == expected_reciprocal &&
         record->final_word_mask ==
             nalloc_bitmap_valid_word(slot_count, last_word);
}

bool nalloc_size_class_try_slot(nalloc_class_id size_class, uintptr_t slab_base,
                                uintptr_t address, nalloc_slot_id *slot) {
  const nalloc_size_class_record *record =
      nalloc_size_class_try_record(size_class);
  if (record == NULL || slot == NULL || address < slab_base) {
    return false;
  }
  const uintptr_t wide_offset = address - slab_base;
  const uint32_t slab_bytes = nalloc_size_class_slab_bytes(record);
  if (wide_offset >= slab_bytes || wide_offset > UINT32_MAX) {
    return false;
  }
  const uint32_t offset = (uint32_t)wide_offset;
  const uint32_t quotient = nalloc_size_class_slot_from_offset(record, offset);
  if (quotient >= nalloc_size_class_slot_count(record) ||
      quotient * nalloc_size_class_size(record) != offset) {
    return false;
  }
  *slot = nalloc_slot_id_make((uint16_t)quotient);
  return true;
}
