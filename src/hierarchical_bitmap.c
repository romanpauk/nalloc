#include "nalloc/internal/hierarchical_bitmap.h"

#include "nalloc/internal/bits.h"

static uint8_t nalloc_hierarchical_bitmap_word_count(uint16_t bit_count) {
  return (uint8_t)((bit_count + UINT16_C(63)) / UINT16_C(64));
}

bool nalloc_hierarchical_bitmap_initialize(nalloc_hierarchical_bitmap *bitmap,
                                           uint16_t bit_count) {
  if (bitmap == NULL || bit_count == 0U ||
      bit_count > NALLOC_HIERARCHICAL_BITMAP_CAPACITY) {
    return false;
  }
  *bitmap = (nalloc_hierarchical_bitmap){0};
  bitmap->bit_count = bit_count;
  return true;
}

bool nalloc_hierarchical_bitmap_set(nalloc_hierarchical_bitmap *bitmap,
                                    uint16_t bit_index) {
  if (bitmap == NULL || bit_index >= bitmap->bit_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(bit_index / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (bit_index % UINT16_C(64));
  if ((bitmap->words[word] & bit) != 0U) {
    return false;
  }
  bitmap->words[word] |= bit;
  bitmap->nonempty_word_mask |= (uint8_t)(UINT8_C(1) << word);
  return true;
}

bool nalloc_hierarchical_bitmap_clear(nalloc_hierarchical_bitmap *bitmap,
                                      uint16_t bit_index) {
  if (bitmap == NULL || bit_index >= bitmap->bit_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(bit_index / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (bit_index % UINT16_C(64));
  if ((bitmap->words[word] & bit) == 0U) {
    return false;
  }
  bitmap->words[word] &= ~bit;
  if (bitmap->words[word] == 0U) {
    bitmap->nonempty_word_mask &= (uint8_t)~(UINT8_C(1) << word);
  }
  return true;
}

bool nalloc_hierarchical_bitmap_find_at_or_after(
    const nalloc_hierarchical_bitmap *bitmap, uint16_t first_bit,
    uint16_t *bit_index) {
  if (bitmap == NULL || bit_index == NULL || first_bit >= bitmap->bit_count ||
      bitmap->nonempty_word_mask == 0U) {
    return false;
  }
  uint8_t word = (uint8_t)(first_bit / UINT16_C(64));
  const uint8_t in_word = (uint8_t)(first_bit % UINT16_C(64));
  uint64_t candidates = bitmap->words[word] & ~nalloc_u64_low_bits(in_word);
  if (candidates == 0U) {
    const uint8_t later_words =
        (uint8_t)(bitmap->nonempty_word_mask &
                  (uint8_t)~nalloc_u64_low_bits((unsigned int)word + 1U));
    if (later_words == 0U) {
      return false;
    }
    word = (uint8_t)nalloc_u64_trailing_zeroes(later_words);
    candidates = bitmap->words[word];
  }
  const uint16_t result =
      (uint16_t)((uint16_t)word * UINT16_C(64) +
                 (uint16_t)nalloc_u64_trailing_zeroes(candidates));
  if (result >= bitmap->bit_count) {
    return false;
  }
  *bit_index = result;
  return true;
}

bool nalloc_hierarchical_bitmap_is_canonical(
    const nalloc_hierarchical_bitmap *bitmap) {
  if (bitmap == NULL || bitmap->bit_count == 0U ||
      bitmap->bit_count > NALLOC_HIERARCHICAL_BITMAP_CAPACITY) {
    return false;
  }
  const uint8_t word_count =
      nalloc_hierarchical_bitmap_word_count(bitmap->bit_count);
  uint8_t expected_nonempty = 0U;
  for (uint8_t word = 0U; word < NALLOC_HIERARCHICAL_BITMAP_WORDS; ++word) {
    const uint16_t first = (uint16_t)((uint16_t)word * UINT16_C(64));
    const uint16_t remaining =
        first < bitmap->bit_count ? (uint16_t)(bitmap->bit_count - first) : 0U;
    const uint64_t valid = nalloc_u64_low_bits((unsigned int)remaining);
    if ((bitmap->words[word] & ~valid) != 0U) {
      return false;
    }
    if (word < word_count && bitmap->words[word] != 0U) {
      expected_nonempty |= (uint8_t)(UINT8_C(1) << word);
    }
  }
  return bitmap->nonempty_word_mask == expected_nonempty;
}
