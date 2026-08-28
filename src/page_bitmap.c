#include "nalloc/internal/page_bitmap.h"

#include <string.h>

#include "nalloc/internal/bits.h"

typedef struct {
  uint8_t prefix;
  uint8_t suffix;
  uint8_t longest;
} nalloc_word_run_summary;

// Compact bitmap helpers intentionally use adjacent integer indices/counts.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static uint8_t nalloc_chunk_page_word_count(uint16_t valid_page_count) {
  return (uint8_t)((valid_page_count + UINT16_C(63)) / UINT16_C(64));
}

static uint8_t nalloc_chunk_page_word_span(uint16_t valid_page_count,
                                           uint8_t word_index) {
  const uint16_t first_page = (uint16_t)((uint16_t)word_index * UINT16_C(64));
  if (first_page >= valid_page_count) {
    return 0U;
  }
  const uint16_t remaining = (uint16_t)(valid_page_count - first_page);
  return remaining >= UINT16_C(64) ? UINT8_C(64) : (uint8_t)remaining;
}

static nalloc_word_run_summary
nalloc_word_run_summary_calculate(uint64_t free_bits, uint8_t span) {
  const uint64_t valid = nalloc_u64_low_bits(span);
  uint64_t remaining = free_bits & valid;
  nalloc_word_run_summary result = {0};
  if (remaining == 0U) {
    return result;
  }

  result.prefix = remaining == valid
                      ? span
                      : (uint8_t)nalloc_u64_trailing_zeroes(~remaining);
  const uint64_t high_aligned = remaining << (UINT8_C(64) - span);
  result.suffix = remaining == valid
                      ? span
                      : (uint8_t)nalloc_u64_leading_zeroes(~high_aligned);

  while (remaining != 0U) {
    const unsigned int skipped = nalloc_u64_trailing_zeroes(remaining);
    remaining >>= skipped;
    const unsigned int run =
        remaining == UINT64_MAX ? 64U : nalloc_u64_trailing_zeroes(~remaining);
    if (run > result.longest) {
      result.longest = (uint8_t)run;
    }
    if (run == 64U) {
      break;
    }
    remaining >>= run;
  }
  return result;
}

static void
nalloc_chunk_page_bitmap_update_word(nalloc_chunk_page_bitmap *bitmap,
                                     uint8_t word_index) {
  const uint8_t span =
      nalloc_chunk_page_word_span(bitmap->valid_page_count, word_index);
  const nalloc_word_run_summary summary =
      nalloc_word_run_summary_calculate(bitmap->free_words[word_index], span);
  bitmap->free_prefix_by_word[word_index] = summary.prefix;
  bitmap->free_suffix_by_word[word_index] = summary.suffix;
  bitmap->free_longest_by_word[word_index] = summary.longest;
  const uint8_t word_bit = (uint8_t)(UINT8_C(1) << word_index);
  if (bitmap->free_words[word_index] == 0U) {
    bitmap->nonempty_word_mask &= (uint8_t)~word_bit;
  } else {
    bitmap->nonempty_word_mask |= word_bit;
  }
}

static void
nalloc_chunk_page_bitmap_update_chunk(nalloc_chunk_page_bitmap *bitmap) {
  uint16_t prefix = 0U;
  uint16_t longest = 0U;
  uint16_t carried_suffix = 0U;
  bool prefix_open = true;
  for (uint8_t word = 0U; word < bitmap->word_count; ++word) {
    const uint8_t span =
        nalloc_chunk_page_word_span(bitmap->valid_page_count, word);
    if (prefix_open) {
      prefix = (uint16_t)(prefix + bitmap->free_prefix_by_word[word]);
      prefix_open = bitmap->free_prefix_by_word[word] == span;
    }
    const uint16_t across =
        (uint16_t)(carried_suffix + bitmap->free_prefix_by_word[word]);
    if (across > longest) {
      longest = across;
    }
    if (bitmap->free_longest_by_word[word] > longest) {
      longest = bitmap->free_longest_by_word[word];
    }
    carried_suffix = bitmap->free_prefix_by_word[word] == span
                         ? (uint16_t)(carried_suffix + span)
                         : bitmap->free_suffix_by_word[word];
  }
  bitmap->free_prefix = prefix;
  bitmap->free_suffix = carried_suffix;
  bitmap->free_longest = longest;
}

static void
nalloc_chunk_page_bitmap_update_range(nalloc_chunk_page_bitmap *bitmap,
                                      uint8_t first_word, uint8_t last_word) {
  for (uint8_t word = first_word; word <= last_word; ++word) {
    nalloc_chunk_page_bitmap_update_word(bitmap, word);
  }
  nalloc_chunk_page_bitmap_update_chunk(bitmap);
}

bool nalloc_chunk_page_bitmap_initialize(nalloc_chunk_page_bitmap *bitmap,
                                         uint16_t valid_page_count,
                                         bool initially_available) {
  if (bitmap == NULL || valid_page_count == 0U ||
      valid_page_count > NALLOC_CHUNK_PAGES) {
    return false;
  }
  *bitmap = (nalloc_chunk_page_bitmap){0};
  bitmap->valid_page_count = valid_page_count;
  bitmap->word_count = nalloc_chunk_page_word_count(valid_page_count);
  if (initially_available) {
    for (uint8_t word = 0U; word < bitmap->word_count; ++word) {
      bitmap->free_words[word] = nalloc_u64_low_bits(
          nalloc_chunk_page_word_span(valid_page_count, word));
    }
  }
  nalloc_chunk_page_bitmap_update_range(bitmap, 0U,
                                        (uint8_t)(bitmap->word_count - 1U));
  return true;
}

bool nalloc_chunk_page_bitmap_allocate(nalloc_chunk_page_bitmap *bitmap,
                                       nalloc_chunk_page_id *page) {
  if (bitmap == NULL || page == NULL || bitmap->nonempty_word_mask == 0U) {
    return false;
  }
  const uint8_t word =
      (uint8_t)nalloc_u64_trailing_zeroes(bitmap->nonempty_word_mask);
  const unsigned int bit = nalloc_u64_trailing_zeroes(bitmap->free_words[word]);
  bitmap->free_words[word] &= ~(UINT64_C(1) << bit);
  nalloc_chunk_page_bitmap_update_range(bitmap, word, word);
  *page = nalloc_chunk_page_id_make(
      (uint16_t)((uint16_t)word * UINT16_C(64) + (uint16_t)bit));
  return true;
}

static uint8_t nalloc_word_find_first_run(uint64_t free_bits,
                                          uint8_t page_count) {
  uint8_t consumed = 0U;
  while (free_bits != 0U) {
    const uint8_t skipped = (uint8_t)nalloc_u64_trailing_zeroes(free_bits);
    consumed = (uint8_t)(consumed + skipped);
    free_bits >>= skipped;
    const uint8_t run = free_bits == UINT64_MAX
                            ? UINT8_C(64)
                            : (uint8_t)nalloc_u64_trailing_zeroes(~free_bits);
    if (run >= page_count) {
      return consumed;
    }
    if (run == UINT8_C(64)) {
      break;
    }
    consumed = (uint8_t)(consumed + run);
    free_bits >>= run;
  }
  return UINT8_MAX;
}

static bool
nalloc_chunk_page_bitmap_find_range(const nalloc_chunk_page_bitmap *bitmap,
                                    uint16_t page_count, uint16_t *first_page) {
  uint16_t carried_suffix = 0U;
  for (uint8_t word = 0U; word < bitmap->word_count; ++word) {
    const uint8_t prefix = bitmap->free_prefix_by_word[word];
    if ((uint16_t)(carried_suffix + prefix) >= page_count) {
      *first_page = (uint16_t)((uint16_t)word * UINT16_C(64) - carried_suffix);
      return true;
    }
    if (page_count <= UINT8_C(64) &&
        bitmap->free_longest_by_word[word] >= page_count) {
      const uint8_t in_word = nalloc_word_find_first_run(
          bitmap->free_words[word], (uint8_t)page_count);
      *first_page = (uint16_t)((uint16_t)word * UINT16_C(64) + in_word);
      return true;
    }
    const uint8_t span =
        nalloc_chunk_page_word_span(bitmap->valid_page_count, word);
    carried_suffix = prefix == span ? (uint16_t)(carried_suffix + span)
                                    : bitmap->free_suffix_by_word[word];
  }
  return false;
}

static uint64_t nalloc_page_range_word_mask(uint16_t first_page,
                                            uint16_t page_count, uint8_t word) {
  const uint16_t word_first = (uint16_t)((uint16_t)word * UINT16_C(64));
  const uint16_t run_end = (uint16_t)(first_page + page_count);
  const uint16_t begin = first_page > word_first ? first_page : word_first;
  const uint16_t word_end = (uint16_t)(word_first + UINT16_C(64));
  const uint16_t end = run_end < word_end ? run_end : word_end;
  return nalloc_u64_low_bits((unsigned int)(end - begin))
         << (begin - word_first);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

bool nalloc_chunk_page_bitmap_allocate_range(nalloc_chunk_page_bitmap *bitmap,
                                             uint16_t page_count,
                                             nalloc_chunk_page_id *first_page) {
  if (!nalloc_chunk_page_bitmap_can_allocate(bitmap, page_count) ||
      first_page == NULL) {
    return false;
  }
  uint16_t first = 0U;
  if (!nalloc_chunk_page_bitmap_find_range(bitmap, page_count, &first)) {
    return false;
  }
  const uint8_t first_word = (uint8_t)(first / UINT16_C(64));
  const uint8_t last_word =
      (uint8_t)((first + page_count - UINT16_C(1)) / UINT16_C(64));
  for (uint8_t word = first_word; word <= last_word; ++word) {
    bitmap->free_words[word] &=
        ~nalloc_page_range_word_mask(first, page_count, word);
  }
  nalloc_chunk_page_bitmap_update_range(bitmap, first_word, last_word);
  *first_page = nalloc_chunk_page_id_make(first);
  return true;
}

bool nalloc_chunk_page_bitmap_try_claim_range(nalloc_chunk_page_bitmap *bitmap,
                                              nalloc_chunk_page_id first_page,
                                              uint16_t page_count) {
  if (bitmap == NULL || !nalloc_chunk_page_id_is_valid(first_page) ||
      page_count == 0U || first_page.value >= bitmap->valid_page_count ||
      page_count > (uint16_t)(bitmap->valid_page_count - first_page.value)) {
    return false;
  }
  const uint8_t first_word = (uint8_t)(first_page.value / UINT16_C(64));
  const uint8_t last_word =
      (uint8_t)((first_page.value + page_count - UINT16_C(1)) / UINT16_C(64));
  for (uint8_t word = first_word; word <= last_word; ++word) {
    const uint64_t mask =
        nalloc_page_range_word_mask(first_page.value, page_count, word);
    if ((bitmap->free_words[word] & mask) != mask) {
      return false;
    }
  }
  for (uint8_t word = first_word; word <= last_word; ++word) {
    bitmap->free_words[word] &=
        ~nalloc_page_range_word_mask(first_page.value, page_count, word);
  }
  nalloc_chunk_page_bitmap_update_range(bitmap, first_word, last_word);
  return true;
}

bool nalloc_chunk_page_bitmap_try_release_range(
    nalloc_chunk_page_bitmap *bitmap, nalloc_chunk_page_id first_page,
    uint16_t page_count) {
  if (bitmap == NULL || !nalloc_chunk_page_id_is_valid(first_page) ||
      page_count == 0U || first_page.value >= bitmap->valid_page_count ||
      page_count > (uint16_t)(bitmap->valid_page_count - first_page.value)) {
    return false;
  }
  const uint8_t first_word = (uint8_t)(first_page.value / UINT16_C(64));
  const uint8_t last_word =
      (uint8_t)((first_page.value + page_count - UINT16_C(1)) / UINT16_C(64));
  for (uint8_t word = first_word; word <= last_word; ++word) {
    const uint64_t mask =
        nalloc_page_range_word_mask(first_page.value, page_count, word);
    if ((bitmap->free_words[word] & mask) != 0U) {
      return false;
    }
  }
  for (uint8_t word = first_word; word <= last_word; ++word) {
    bitmap->free_words[word] |=
        nalloc_page_range_word_mask(first_page.value, page_count, word);
  }
  nalloc_chunk_page_bitmap_update_range(bitmap, first_word, last_word);
  return true;
}

bool nalloc_chunk_page_bitmap_range_is_allocated(
    const nalloc_chunk_page_bitmap *bitmap, nalloc_chunk_page_id first_page,
    uint16_t page_count) {
  if (bitmap == NULL || !nalloc_chunk_page_id_is_valid(first_page) ||
      page_count == 0U || first_page.value >= bitmap->valid_page_count ||
      page_count > (uint16_t)(bitmap->valid_page_count - first_page.value)) {
    return false;
  }
  const uint8_t first_word = (uint8_t)(first_page.value / UINT16_C(64));
  const uint8_t last_word =
      (uint8_t)((first_page.value + page_count - UINT16_C(1)) / UINT16_C(64));
  for (uint8_t word = first_word; word <= last_word; ++word) {
    const uint64_t mask =
        nalloc_page_range_word_mask(first_page.value, page_count, word);
    if ((bitmap->free_words[word] & mask) != 0U) {
      return false;
    }
  }
  return true;
}

bool nalloc_chunk_page_bitmap_is_canonical(
    const nalloc_chunk_page_bitmap *bitmap) {
  if (bitmap == NULL || bitmap->valid_page_count == 0U ||
      bitmap->valid_page_count > NALLOC_CHUNK_PAGES ||
      bitmap->word_count !=
          nalloc_chunk_page_word_count(bitmap->valid_page_count) ||
      bitmap->huge_page_advised > 1U) {
    return false;
  }
  nalloc_chunk_page_bitmap expected = *bitmap;
  memset(expected.free_prefix_by_word, 0, sizeof(expected.free_prefix_by_word));
  memset(expected.free_suffix_by_word, 0, sizeof(expected.free_suffix_by_word));
  memset(expected.free_longest_by_word, 0,
         sizeof(expected.free_longest_by_word));
  expected.nonempty_word_mask = 0U;
  expected.free_prefix = 0U;
  expected.free_suffix = 0U;
  expected.free_longest = 0U;
  for (uint8_t word = 0U; word < NALLOC_CHUNK_PAGE_BITMAP_WORDS; ++word) {
    const uint8_t span =
        nalloc_chunk_page_word_span(bitmap->valid_page_count, word);
    if ((bitmap->free_words[word] & ~nalloc_u64_low_bits(span)) != 0U) {
      return false;
    }
  }
  nalloc_chunk_page_bitmap_update_range(&expected, 0U,
                                        (uint8_t)(expected.word_count - 1U));
  return memcmp(expected.free_prefix_by_word, bitmap->free_prefix_by_word,
                sizeof(bitmap->free_prefix_by_word)) == 0 &&
         memcmp(expected.free_suffix_by_word, bitmap->free_suffix_by_word,
                sizeof(bitmap->free_suffix_by_word)) == 0 &&
         memcmp(expected.free_longest_by_word, bitmap->free_longest_by_word,
                sizeof(bitmap->free_longest_by_word)) == 0 &&
         expected.nonempty_word_mask == bitmap->nonempty_word_mask &&
         expected.free_prefix == bitmap->free_prefix &&
         expected.free_suffix == bitmap->free_suffix &&
         expected.free_longest == bitmap->free_longest;
}

uint16_t
nalloc_chunk_page_bitmap_available(const nalloc_chunk_page_bitmap *bitmap) {
  if (!nalloc_chunk_page_bitmap_is_canonical(bitmap)) {
    return 0U;
  }
  uint16_t available = 0U;
  for (uint8_t word = 0U; word < bitmap->word_count; ++word) {
    available = (uint16_t)(available + nalloc_u64_population_count(
                                           bitmap->free_words[word]));
  }
  return available;
}
