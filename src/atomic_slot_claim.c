#include "nalloc/internal/atomic_slot_claim.h"

#include <stddef.h>

#include "nalloc/internal/bits.h"

// Count and compact word index deliberately retain their domain storage types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
static uint64_t nalloc_atomic_slot_claim_valid_word(uint16_t slot_count,
                                                    uint8_t word) {
  const uint16_t first = (uint16_t)((uint16_t)word * UINT16_C(64));
  if (first >= slot_count) {
    return UINT64_C(0);
  }
  return nalloc_u64_low_bits((unsigned int)(slot_count - first));
}

bool nalloc_atomic_slot_claim_atomics_are_lock_free_unchecked(
    const nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    const nalloc_atomic_slot_claim_summary *nonempty_word_mask) {
  if (!atomic_is_lock_free(nonempty_word_mask)) {
    return false;
  }
  for (uint8_t word = 0U; word < NALLOC_ATOMIC_SLOT_CLAIM_WORDS; ++word) {
    if (!atomic_is_lock_free(&available_words[word])) {
      return false;
    }
  }
  return true;
}

bool nalloc_atomic_slot_claim_initialize_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot_count) {
  const uint8_t word_count = nalloc_atomic_slot_claim_word_count(slot_count);
  for (uint8_t word = 0U; word < NALLOC_ATOMIC_SLOT_CLAIM_WORDS; ++word) {
    atomic_init(&available_words[word],
                nalloc_atomic_slot_claim_valid_word(slot_count, word));
  }
  atomic_init(nonempty_word_mask, (uint32_t)nalloc_u64_low_bits(word_count));
  return nalloc_atomic_slot_claim_atomics_are_lock_free_unchecked(
      available_words, nonempty_word_mask);
}

static void nalloc_atomic_slot_claim_repair_empty_summary(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint8_t word) {
  const uint32_t summary_bit = UINT32_C(1) << word;
  (void)atomic_fetch_and_explicit(nonempty_word_mask, ~summary_bit,
                                  memory_order_relaxed);
  if (atomic_load_explicit(&available_words[word], memory_order_acquire) !=
      0U) {
    (void)atomic_fetch_or_explicit(nonempty_word_mask, summary_bit,
                                   memory_order_relaxed);
  }
}

// Compact search/mapping values deliberately retain their domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static bool nalloc_atomic_slot_claim_try_word(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint8_t word,
    bool repair_missing_summary, uint64_t allowed, uint32_t mapped_base,
    uint32_t mapped_stride, uint32_t *mapped_value) {
  uint64_t observed =
      atomic_load_explicit(&available_words[word], memory_order_relaxed);
  for (;;) {
    const uint64_t candidates = observed & allowed;
    if (candidates == 0U) {
      if (observed == 0U) {
        nalloc_atomic_slot_claim_repair_empty_summary(available_words,
                                                      nonempty_word_mask, word);
      }
      return false;
    }
    const unsigned int bit = nalloc_u64_trailing_zeroes(candidates);
    const uint64_t desired = observed & ~(UINT64_C(1) << bit);
    if (atomic_compare_exchange_weak_explicit(&available_words[word], &observed,
                                              desired, memory_order_acquire,
                                              memory_order_relaxed)) {
      const uint32_t summary_bit = UINT32_C(1) << word;
      if (desired == 0U) {
        nalloc_atomic_slot_claim_repair_empty_summary(available_words,
                                                      nonempty_word_mask, word);
      } else if (repair_missing_summary) {
        (void)atomic_fetch_or_explicit(nonempty_word_mask, summary_bit,
                                       memory_order_relaxed);
      }
      const uint16_t local =
          (uint16_t)((uint16_t)word * UINT16_C(64) + (uint16_t)bit);
      *mapped_value = mapped_base + (uint32_t)local * mapped_stride;
      return true;
    }
  }
}

static bool nalloc_atomic_slot_claim_search(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot_count,
    uint8_t word_count, uint16_t start_slot, bool require_summary,
    uint32_t summary, uint32_t mapped_base, uint32_t mapped_stride,
    uint32_t *mapped_value) {
  const uint8_t start_word = (uint8_t)(start_slot / UINT16_C(64));
  const unsigned int start_bit = start_slot % UINT16_C(64);
  for (uint8_t offset = 0U; offset < word_count; ++offset) {
    const uint8_t word =
        (uint8_t)(((uint16_t)start_word + offset) % word_count);
    const uint32_t summary_bit = UINT32_C(1) << word;
    if (require_summary && (summary & summary_bit) == 0U) {
      continue;
    }
    uint64_t allowed = nalloc_atomic_slot_claim_valid_word(slot_count, word);
    if (offset == 0U) {
      allowed &= ~nalloc_u64_low_bits(start_bit);
    }
    if (nalloc_atomic_slot_claim_try_word(
            available_words, nonempty_word_mask, word, !require_summary,
            allowed, mapped_base, mapped_stride, mapped_value)) {
      return true;
    }
  }

  if (start_bit == 0U) {
    return false;
  }
  const uint32_t summary_bit = UINT32_C(1) << start_word;
  return (!require_summary || (summary & summary_bit) != 0U) &&
         nalloc_atomic_slot_claim_try_word(
             available_words, nonempty_word_mask, start_word, !require_summary,
             nalloc_u64_low_bits(start_bit), mapped_base, mapped_stride,
             mapped_value);
}

bool nalloc_atomic_slot_claim_try_mapped_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot_count,
    uint8_t word_count, uint16_t start_slot, uint32_t mapped_base,
    uint32_t mapped_stride, uint32_t *mapped_value) {
  const uint32_t valid_summary = (uint32_t)nalloc_u64_low_bits(word_count);
  const uint32_t summary =
      atomic_load_explicit(nonempty_word_mask, memory_order_relaxed) &
      valid_summary;
  if (summary != 0U && nalloc_atomic_slot_claim_search(
                           available_words, nonempty_word_mask, slot_count,
                           word_count, start_slot, true, summary, mapped_base,
                           mapped_stride, mapped_value)) {
    return true;
  }
  return nalloc_atomic_slot_claim_search(
      available_words, nonempty_word_mask, slot_count, word_count, start_slot,
      false, valid_summary, mapped_base, mapped_stride, mapped_value);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

bool nalloc_atomic_slot_claim_try_exact_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot) {
  const uint8_t word = (uint8_t)(slot / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (slot % UINT16_C(64));
  uint64_t observed =
      atomic_load_explicit(&available_words[word], memory_order_relaxed);
  while ((observed & bit) != 0U) {
    const uint64_t desired = observed & ~bit;
    if (atomic_compare_exchange_weak_explicit(&available_words[word], &observed,
                                              desired, memory_order_acquire,
                                              memory_order_relaxed)) {
      if (desired == 0U) {
        nalloc_atomic_slot_claim_repair_empty_summary(available_words,
                                                      nonempty_word_mask, word);
      }
      return true;
    }
  }
  return false;
}

bool nalloc_atomic_slot_claim_release_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot) {
  const uint8_t word = (uint8_t)(slot / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (slot % UINT16_C(64));
  const uint64_t previous = atomic_fetch_or_explicit(&available_words[word],
                                                     bit, memory_order_release);
  if (previous == 0U) {
    (void)atomic_fetch_or_explicit(nonempty_word_mask, UINT32_C(1) << word,
                                   memory_order_relaxed);
  }
  return (previous & bit) == 0U;
}

bool nalloc_atomic_slot_claim_has_available_unchecked(
    const nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    uint8_t word_count) {
  for (uint8_t word = 0U; word < word_count; ++word) {
    if (atomic_load_explicit(&available_words[word], memory_order_acquire) !=
        0U) {
      return true;
    }
  }
  return false;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
void nalloc_atomic_slot_claim_snapshot_read_unchecked(
    const nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    const nalloc_atomic_slot_claim_summary *nonempty_word_mask,
    uint16_t slot_count, uint8_t word_count,
    nalloc_atomic_slot_claim_snapshot *snapshot) {
  *snapshot = (nalloc_atomic_slot_claim_snapshot){0};
  snapshot->slot_count = slot_count;
  snapshot->word_count = word_count;
  snapshot->nonempty_word_mask =
      atomic_load_explicit(nonempty_word_mask, memory_order_relaxed);
  for (uint8_t word = 0U; word < NALLOC_ATOMIC_SLOT_CLAIM_WORDS; ++word) {
    snapshot->available_words[word] =
        atomic_load_explicit(&available_words[word], memory_order_relaxed);
    snapshot->available_count =
        (uint16_t)(snapshot->available_count +
                   nalloc_u64_population_count(
                       snapshot->available_words[word]));
  }
}
// NOLINTEND(bugprone-easily-swappable-parameters)

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool nalloc_atomic_slot_claim_is_canonical_unchecked(
    const nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    const nalloc_atomic_slot_claim_summary *nonempty_word_mask,
    uint16_t slot_count, uint8_t word_count) {
  nalloc_atomic_slot_claim_snapshot snapshot;
  nalloc_atomic_slot_claim_snapshot_read_unchecked(
      available_words, nonempty_word_mask, slot_count, word_count, &snapshot);
  uint32_t expected_summary = 0U;
  for (uint8_t word = 0U; word < NALLOC_ATOMIC_SLOT_CLAIM_WORDS; ++word) {
    const uint64_t valid =
        nalloc_atomic_slot_claim_valid_word(slot_count, word);
    if ((snapshot.available_words[word] & ~valid) != 0U) {
      return false;
    }
    if (snapshot.available_words[word] != 0U) {
      expected_summary |= UINT32_C(1) << word;
    }
  }
  return snapshot.nonempty_word_mask == expected_summary;
}
// NOLINTEND(bugprone-easily-swappable-parameters)
