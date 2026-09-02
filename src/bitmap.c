#include "nalloc/internal/bitmap.h"

#include <string.h>

bool nalloc_local_bitmap_initialize(nalloc_local_bitmap *bitmap,
                                    uint16_t slot_count,
                                    bool initially_available) {
  if (bitmap == NULL || slot_count == 0U ||
      slot_count > NALLOC_BITMAP_MAX_SLOTS) {
    return false;
  }
  *bitmap = (nalloc_local_bitmap){0};
  bitmap->slot_count = slot_count;
  bitmap->word_count = nalloc_bitmap_word_count(slot_count);
  if (!initially_available) {
    return true;
  }
  for (uint8_t word_index = 0U; word_index < bitmap->word_count; ++word_index) {
    bitmap->free_words[word_index] =
        nalloc_bitmap_valid_word(slot_count, word_index);
  }
  bitmap->nonempty_word_mask = (uint8_t)nalloc_u64_low_bits(bitmap->word_count);
  return true;
}

static NALLOC_NOINLINE NALLOC_COLD bool
nalloc_local_bitmap_extract_slots(nalloc_local_bitmap *bitmap,
                                  nalloc_slot_id *slot) {
  uint8_t cached = 0U;
  while (cached < NALLOC_BITMAP_SLOT_CACHE_CAPACITY &&
         bitmap->nonempty_word_mask != 0U) {
    const uint8_t word_index =
        (uint8_t)nalloc_u64_trailing_zeroes(bitmap->nonempty_word_mask);
    uint64_t available = bitmap->free_words[word_index];
    while (cached < NALLOC_BITMAP_SLOT_CACHE_CAPACITY && available != 0U) {
      const unsigned int bit_index = nalloc_u64_trailing_zeroes(available);
      bitmap->cached_slots[cached] =
          (uint8_t)((uint16_t)word_index * NALLOC_BITMAP_WORD_BITS + bit_index);
      ++cached;
      available &= available - UINT64_C(1);
    }
    bitmap->free_words[word_index] = available;
    if (available == 0U) {
      bitmap->nonempty_word_mask &= (uint8_t)~(UINT8_C(1) << word_index);
    }
  }
  for (uint8_t low = 0U, high = (uint8_t)(cached - UINT8_C(1)); low < high;
       ++low, --high) {
    const uint8_t saved = bitmap->cached_slots[low];
    bitmap->cached_slots[low] = bitmap->cached_slots[high];
    bitmap->cached_slots[high] = saved;
  }
  bitmap->cached_count = cached;
  return nalloc_local_bitmap_take_slot(bitmap, slot);
}

bool nalloc_local_bitmap_allocate_transition(nalloc_local_bitmap *bitmap,
                                             nalloc_slot_id *slot) {
  if (bitmap->nonempty_word_mask == 0U) {
    return false;
  }
  const uint8_t word_index =
      (uint8_t)nalloc_u64_trailing_zeroes(bitmap->nonempty_word_mask);
  const uint64_t available = bitmap->free_words[word_index];
  const unsigned int first = nalloc_u64_trailing_zeroes(available);
  const uint64_t shifted = available >> first;
  const unsigned int count =
      shifted == UINT64_MAX ? 64U : nalloc_u64_trailing_zeroes(~shifted);
  if (count < NALLOC_BITMAP_CONTIGUOUS_MIN_SLOTS) {
    return nalloc_local_bitmap_extract_slots(bitmap, slot);
  }
  const uint64_t slot_mask = nalloc_u64_low_bits(count) << first;
  bitmap->free_words[word_index] = available & ~slot_mask;
  if (bitmap->free_words[word_index] == 0U) {
    bitmap->nonempty_word_mask &= (uint8_t)~(UINT8_C(1) << word_index);
  }
  bitmap->first_contiguous_slot =
      (uint8_t)((uint16_t)word_index * NALLOC_BITMAP_WORD_BITS + first);
  bitmap->contiguous_slot_count = (uint8_t)count;
  return nalloc_local_bitmap_take_slot(bitmap, slot);
}

bool nalloc_local_bitmap_try_return(nalloc_local_bitmap *bitmap,
                                    nalloc_slot_id slot) {
  if (bitmap == NULL || slot.value >= bitmap->slot_count) {
    return false;
  }
  const uint8_t word_index = (uint8_t)(slot.value / NALLOC_BITMAP_WORD_BITS);
  const uint64_t bit = UINT64_C(1) << (slot.value % NALLOC_BITMAP_WORD_BITS);
  if ((bitmap->free_words[word_index] & bit) != 0U ||
      (slot.value >= bitmap->first_contiguous_slot &&
       slot.value - bitmap->first_contiguous_slot <
           bitmap->contiguous_slot_count)) {
    return false;
  }
  for (uint8_t index = 0U; index < bitmap->cached_count; ++index) {
    if (bitmap->cached_slots[index] == slot.value) {
      return false;
    }
  }
  nalloc_local_bitmap_return(bitmap, slot);
  return true;
}

static NALLOC_NOINLINE NALLOC_COLD uint64_t nalloc_local_bitmap_consumable_word(
    const nalloc_local_bitmap *bitmap, uint8_t word_index) {
  uint64_t consumable_word = 0U;
  for (uint8_t index = 0U; index < bitmap->cached_count; ++index) {
    const uint8_t slot = bitmap->cached_slots[index];
    if (slot / NALLOC_BITMAP_WORD_BITS == word_index) {
      consumable_word |= UINT64_C(1) << (slot % NALLOC_BITMAP_WORD_BITS);
    }
  }
  if (bitmap->contiguous_slot_count != 0U &&
      bitmap->first_contiguous_slot / NALLOC_BITMAP_WORD_BITS == word_index) {
    consumable_word |=
        nalloc_u64_low_bits(bitmap->contiguous_slot_count)
        << (bitmap->first_contiguous_slot % NALLOC_BITMAP_WORD_BITS);
  }
  return consumable_word;
}

bool nalloc_local_bitmap_is_canonical(const nalloc_local_bitmap *bitmap) {
  if (bitmap == NULL || bitmap->slot_count == 0U ||
      bitmap->slot_count > NALLOC_BITMAP_MAX_SLOTS ||
      bitmap->word_count != nalloc_bitmap_word_count(bitmap->slot_count) ||
      bitmap->cached_count > NALLOC_BITMAP_SLOT_CACHE_CAPACITY ||
      bitmap->contiguous_slot_count > NALLOC_BITMAP_WORD_BITS ||
      (bitmap->contiguous_slot_count != 0U &&
       (bitmap->first_contiguous_slot >= bitmap->slot_count ||
        bitmap->first_contiguous_slot % NALLOC_BITMAP_WORD_BITS +
                bitmap->contiguous_slot_count >
            NALLOC_BITMAP_WORD_BITS ||
        (uint16_t)bitmap->first_contiguous_slot +
                bitmap->contiguous_slot_count >
            bitmap->slot_count))) {
    return false;
  }
  uint64_t consumable_words[NALLOC_BITMAP_MAX_WORDS] = {0U, 0U, 0U, 0U};
  for (uint8_t index = 0U; index < bitmap->cached_count; ++index) {
    const uint8_t slot = bitmap->cached_slots[index];
    if (slot >= bitmap->slot_count) {
      return false;
    }
    const uint8_t word_index = (uint8_t)(slot / NALLOC_BITMAP_WORD_BITS);
    const uint64_t bit = UINT64_C(1) << (slot % NALLOC_BITMAP_WORD_BITS);
    if ((consumable_words[word_index] & bit) != 0U) {
      return false;
    }
    consumable_words[word_index] |= bit;
  }
  if (bitmap->contiguous_slot_count != 0U) {
    const uint8_t word_index =
        (uint8_t)(bitmap->first_contiguous_slot / NALLOC_BITMAP_WORD_BITS);
    const uint64_t slot_mask =
        nalloc_u64_low_bits(bitmap->contiguous_slot_count)
        << (bitmap->first_contiguous_slot % NALLOC_BITMAP_WORD_BITS);
    if ((consumable_words[word_index] & slot_mask) != 0U) {
      return false;
    }
    consumable_words[word_index] |= slot_mask;
  }
  uint8_t expected_nonempty = 0U;
  for (uint8_t word_index = 0U; word_index < NALLOC_BITMAP_MAX_WORDS;
       ++word_index) {
    const uint64_t valid =
        nalloc_bitmap_valid_word(bitmap->slot_count, word_index);
    const uint64_t consumable = consumable_words[word_index];
    if ((bitmap->free_words[word_index] & ~valid) != 0U ||
        (bitmap->free_words[word_index] & consumable) != 0U) {
      return false;
    }
    if (bitmap->free_words[word_index] != 0U) {
      expected_nonempty |= (uint8_t)(UINT8_C(1) << word_index);
    }
  }
  if (bitmap->nonempty_word_mask != expected_nonempty) {
    return false;
  }
  return true;
}

uint16_t
nalloc_local_bitmap_available_if_valid(const nalloc_local_bitmap *bitmap) {
  if (!nalloc_local_bitmap_is_canonical(bitmap)) {
    return 0U;
  }
  return nalloc_local_bitmap_available(bitmap);
}

void nalloc_remote_bitmap_initialize(nalloc_remote_bitmap *bitmap) {
  for (uint8_t word_index = 0U; word_index < NALLOC_BITMAP_STORAGE_WORDS;
       ++word_index) {
    atomic_init(&bitmap->returned_words[word_index], UINT64_C(0));
  }
}

static uint64_t remote_return(nalloc_remote_bitmap *bitmap,
                              nalloc_slot_id slot) {
  return nalloc_remote_bitmap_return_slot_inline(bitmap, slot.value);
}

void nalloc_remote_bitmap_return(nalloc_remote_bitmap *bitmap,
                                 nalloc_slot_id slot) {
  nalloc_remote_bitmap_return_inline(bitmap, slot);
}

bool nalloc_remote_bitmap_try_return(nalloc_remote_bitmap *bitmap,
                                     uint16_t slot_count, nalloc_slot_id slot) {
  if (bitmap == NULL || slot_count == 0U ||
      slot_count > NALLOC_BITMAP_MAX_SLOTS || slot.value >= slot_count) {
    return false;
  }
  const uint64_t bit = UINT64_C(1) << (slot.value % NALLOC_BITMAP_WORD_BITS);
  return (remote_return(bitmap, slot) & bit) == 0U;
}

static uint64_t take_remote_word(nalloc_remote_bitmap *bitmap,
                                 uint8_t word_index) {
  return nalloc_remote_bitmap_take_word(bitmap, word_index);
}

static void merge_remote_word(nalloc_local_bitmap *local, uint8_t word_index,
                              uint64_t returned) {
  local->free_words[word_index] |= returned;
  if (returned != 0U) {
    local->nonempty_word_mask |= (uint8_t)(UINT8_C(1) << word_index);
  }
}

void nalloc_remote_bitmap_drain(nalloc_local_bitmap *local,
                                nalloc_remote_bitmap *remote) {
  for (uint8_t word_index = 0U; word_index < local->word_count; ++word_index) {
    merge_remote_word(local, word_index, take_remote_word(remote, word_index));
  }
}

void nalloc_remote_bitmap_drain_report(nalloc_local_bitmap *local,
                                       nalloc_remote_bitmap *remote,
                                       nalloc_bitmap_drain_result *report) {
  *report = (nalloc_bitmap_drain_result){0};
  for (uint8_t word_index = 0U; word_index < local->word_count; ++word_index) {
    const uint64_t returned = take_remote_word(remote, word_index);
    report->returned_words[word_index] = returned;
    report->returned_count = (uint16_t)(report->returned_count +
                                        nalloc_u64_population_count(returned));
    if (((local->free_words[word_index] |
          nalloc_local_bitmap_consumable_word(local, word_index)) &
         returned) != 0U) {
      report->overlap_with_local = true;
    }
    merge_remote_word(local, word_index, returned);
  }
}

bool nalloc_remote_bitmap_try_drain(nalloc_local_bitmap *local,
                                    nalloc_remote_bitmap *remote,
                                    nalloc_bitmap_drain_result *result) {
  if (!nalloc_local_bitmap_is_canonical(local) || remote == NULL ||
      result == NULL) {
    return false;
  }
  nalloc_remote_bitmap_drain_report(local, remote, result);
  return true;
}

uint16_t nalloc_remote_bitmap_pending(const nalloc_remote_bitmap *bitmap,
                                      uint8_t word_count) {
  if (bitmap == NULL || word_count == 0U ||
      word_count > NALLOC_BITMAP_STORAGE_WORDS) {
    return 0U;
  }
  uint16_t pending = 0U;
  for (uint8_t word_index = 0U; word_index < word_count; ++word_index) {
    const uint64_t returned =
        nalloc_remote_bitmap_load_word(bitmap, word_index);
    pending = (uint16_t)(pending + nalloc_u64_population_count(returned));
  }
  return pending;
}

bool nalloc_bitmap_try_snapshot(const nalloc_local_bitmap *local,
                                const nalloc_remote_bitmap *remote,
                                nalloc_bitmap_snapshot *snapshot) {
  if (!nalloc_local_bitmap_is_canonical(local) || remote == NULL ||
      snapshot == NULL) {
    return false;
  }
  nalloc_bitmap_snapshot candidate = {
      (uint16_t)((uint16_t)local->cached_count + local->contiguous_slot_count),
      0U, 0U};
  for (uint8_t word_index = 0U; word_index < NALLOC_BITMAP_MAX_WORDS;
       ++word_index) {
    const uint64_t valid =
        nalloc_bitmap_valid_word(local->slot_count, word_index);
    const uint64_t returned =
        nalloc_remote_bitmap_load_word(remote, word_index);
    if ((returned & ~valid) != 0U ||
        (returned & (local->free_words[word_index] |
                     nalloc_local_bitmap_consumable_word(local, word_index))) !=
            0U) {
      return false;
    }
    candidate.available =
        (uint16_t)(candidate.available +
                   nalloc_u64_population_count(local->free_words[word_index]));
    candidate.remote_pending =
        (uint16_t)(candidate.remote_pending +
                   nalloc_u64_population_count(returned));
  }
  for (uint8_t word_index = NALLOC_BITMAP_MAX_WORDS;
       word_index < NALLOC_BITMAP_STORAGE_WORDS; ++word_index) {
    if (nalloc_remote_bitmap_load_word(remote, word_index) != 0U) {
      return false;
    }
  }
  candidate.live = (uint16_t)(local->slot_count - candidate.available -
                              candidate.remote_pending);
  *snapshot = candidate;
  return true;
}

bool nalloc_remote_bitmap_atomics_are_lock_free(
    const nalloc_remote_bitmap *bitmap) {
  return bitmap != NULL && atomic_is_lock_free(&bitmap->returned_words[0]);
}
