#include "nalloc/internal/chunk_claim.h"

#include "nalloc/internal/bits.h"

static uint8_t nalloc_chunk_claim_word_count(uint16_t chunk_count) {
  return (uint8_t)((chunk_count + UINT16_C(63)) / UINT16_C(64));
}

// Count and compact word index deliberately retain their domain storage types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
static uint64_t nalloc_chunk_claim_valid_word(uint16_t chunk_count,
                                              uint8_t word) {
  const uint16_t first = (uint16_t)((uint16_t)word * UINT16_C(64));
  if (first >= chunk_count) {
    return UINT64_C(0);
  }
  return nalloc_u64_low_bits((unsigned int)(chunk_count - first));
}

static bool nalloc_chunk_claim_dimensions_are_valid(nalloc_chunk_id first_chunk,
                                                    uint16_t chunk_count) {
  return nalloc_chunk_id_is_valid(first_chunk) && chunk_count != 0U &&
         chunk_count <= NALLOC_CHUNK_CLAIM_CAPACITY &&
         first_chunk.value % NALLOC_CHUNK_CLAIM_CAPACITY == 0U &&
         first_chunk.value <= UINT32_MAX - (uint32_t)chunk_count;
}

static bool nalloc_chunk_claim_group_context_is_valid(
    const nalloc_chunk_claim_group *group) {
  return group != NULL &&
         nalloc_chunk_claim_dimensions_are_valid(group->first_chunk,
                                                 group->chunk_count) &&
         group->word_count == nalloc_chunk_claim_word_count(group->chunk_count);
}

bool nalloc_chunk_claim_group_atomics_are_lock_free(
    const nalloc_chunk_claim_group *group) {
  if (group == NULL || !atomic_is_lock_free(&group->nonempty_word_mask)) {
    return false;
  }
  for (uint8_t word = 0U; word < NALLOC_CHUNK_CLAIM_WORDS; ++word) {
    if (!atomic_is_lock_free(&group->available_words[word])) {
      return false;
    }
  }
  return true;
}

bool nalloc_chunk_claim_group_initialize(nalloc_chunk_claim_group *group,
                                         nalloc_chunk_id first_chunk,
                                         uint16_t chunk_count) {
  if (group == NULL ||
      !nalloc_chunk_claim_dimensions_are_valid(first_chunk, chunk_count)) {
    return false;
  }
  const uint8_t word_count = nalloc_chunk_claim_word_count(chunk_count);
  for (uint8_t word = 0U; word < NALLOC_CHUNK_CLAIM_WORDS; ++word) {
    atomic_init(&group->available_words[word],
                nalloc_chunk_claim_valid_word(chunk_count, word));
  }
  atomic_init(&group->nonempty_word_mask,
              (uint32_t)nalloc_u64_low_bits(word_count));
  group->first_chunk = first_chunk;
  group->chunk_count = chunk_count;
  group->word_count = word_count;
  group->reserved = 0U;
  for (size_t index = 0U; index < sizeof(group->padding); ++index) {
    group->padding[index] = 0U;
  }
  return nalloc_chunk_claim_group_atomics_are_lock_free(group);
}

static void
nalloc_chunk_claim_repair_empty_summary(nalloc_chunk_claim_group *group,
                                        uint8_t word) {
  const uint32_t summary_bit = UINT32_C(1) << word;
  (void)atomic_fetch_and_explicit(&group->nonempty_word_mask, ~summary_bit,
                                  memory_order_relaxed);
  if (atomic_load_explicit(&group->available_words[word],
                           memory_order_acquire) != 0U) {
    (void)atomic_fetch_or_explicit(&group->nonempty_word_mask, summary_bit,
                                   memory_order_relaxed);
  }
}

static bool nalloc_chunk_claim_try_word(nalloc_chunk_claim_group *group,
                                        uint8_t word,
                                        bool repair_missing_summary,
                                        uint64_t allowed,
                                        nalloc_chunk_id *claimed_chunk) {
  uint64_t observed =
      atomic_load_explicit(&group->available_words[word], memory_order_relaxed);
  for (;;) {
    const uint64_t candidates = observed & allowed;
    if (candidates == 0U) {
      if (observed == 0U) {
        nalloc_chunk_claim_repair_empty_summary(group, word);
      }
      return false;
    }
    const unsigned int bit = nalloc_u64_trailing_zeroes(candidates);
    const uint64_t desired = observed & ~(UINT64_C(1) << bit);
    if (atomic_compare_exchange_weak_explicit(
            &group->available_words[word], &observed, desired,
            memory_order_acquire, memory_order_relaxed)) {
      const uint32_t summary_bit = UINT32_C(1) << word;
      if (desired == 0U) {
        nalloc_chunk_claim_repair_empty_summary(group, word);
      } else if (repair_missing_summary) {
        (void)atomic_fetch_or_explicit(&group->nonempty_word_mask, summary_bit,
                                       memory_order_relaxed);
      }
      claimed_chunk->value =
          group->first_chunk.value + (uint32_t)word * UINT32_C(64) + bit;
      return true;
    }
  }
}

static bool nalloc_chunk_claim_search(nalloc_chunk_claim_group *group,
                                      uint16_t start_local,
                                      bool require_summary, uint32_t summary,
                                      nalloc_chunk_id *claimed_chunk) {
  const uint8_t start_word = (uint8_t)(start_local / UINT16_C(64));
  const unsigned int start_bit = start_local % UINT16_C(64);
  for (uint8_t offset = 0U; offset < group->word_count; ++offset) {
    const uint8_t word =
        (uint8_t)(((uint16_t)start_word + offset) % group->word_count);
    const uint32_t summary_bit = UINT32_C(1) << word;
    if (require_summary && (summary & summary_bit) == 0U) {
      continue;
    }
    uint64_t allowed = nalloc_chunk_claim_valid_word(group->chunk_count, word);
    if (offset == 0U) {
      allowed &= ~nalloc_u64_low_bits(start_bit);
    }
    if (nalloc_chunk_claim_try_word(group, word, !require_summary, allowed,
                                    claimed_chunk)) {
      return true;
    }
  }

  if (start_bit == 0U) {
    return false;
  }
  const uint32_t summary_bit = UINT32_C(1) << start_word;
  return (!require_summary || (summary & summary_bit) != 0U) &&
         nalloc_chunk_claim_try_word(group, start_word, !require_summary,
                                     nalloc_u64_low_bits(start_bit),
                                     claimed_chunk);
}

bool nalloc_chunk_claim_group_try_claim(nalloc_chunk_claim_group *group,
                                        uint16_t start_local,
                                        nalloc_chunk_id *claimed_chunk) {
  if (!nalloc_chunk_claim_group_context_is_valid(group) ||
      claimed_chunk == NULL || start_local >= group->chunk_count) {
    return false;
  }
  const uint32_t valid_summary =
      (uint32_t)nalloc_u64_low_bits(group->word_count);
  const uint32_t summary =
      atomic_load_explicit(&group->nonempty_word_mask, memory_order_relaxed) &
      valid_summary;
  if (summary != 0U && nalloc_chunk_claim_search(group, start_local, true,
                                                 summary, claimed_chunk)) {
    return true;
  }
  return nalloc_chunk_claim_search(group, start_local, false, valid_summary,
                                   claimed_chunk);
}

bool nalloc_chunk_claim_group_release_checked(nalloc_chunk_claim_group *group,
                                              nalloc_chunk_id chunk) {
  if (!nalloc_chunk_claim_group_context_is_valid(group) ||
      !nalloc_chunk_id_is_valid(chunk) ||
      chunk.value < group->first_chunk.value) {
    return false;
  }
  const uint32_t local = chunk.value - group->first_chunk.value;
  if (local >= group->chunk_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(local / UINT32_C(64));
  const uint64_t bit = UINT64_C(1) << (local % UINT32_C(64));
  const uint64_t previous = atomic_fetch_or_explicit(
      &group->available_words[word], bit, memory_order_release);
  if (previous == 0U) {
    (void)atomic_fetch_or_explicit(&group->nonempty_word_mask,
                                   UINT32_C(1) << word, memory_order_relaxed);
  }
  return (previous & bit) == 0U;
}

bool nalloc_chunk_claim_group_has_available(
    const nalloc_chunk_claim_group *group) {
  if (!nalloc_chunk_claim_group_context_is_valid(group)) {
    return false;
  }
  for (uint8_t word = 0U; word < group->word_count; ++word) {
    if (atomic_load_explicit(&group->available_words[word],
                             memory_order_acquire) != 0U) {
      return true;
    }
  }
  return false;
}

bool nalloc_chunk_claim_group_snapshot_read(
    const nalloc_chunk_claim_group *group,
    nalloc_chunk_claim_snapshot *snapshot) {
  if (!nalloc_chunk_claim_group_context_is_valid(group) || snapshot == NULL) {
    return false;
  }
  *snapshot = (nalloc_chunk_claim_snapshot){0};
  snapshot->first_chunk = group->first_chunk;
  snapshot->chunk_count = group->chunk_count;
  snapshot->word_count = group->word_count;
  snapshot->nonempty_word_mask =
      atomic_load_explicit(&group->nonempty_word_mask, memory_order_relaxed);
  for (uint8_t word = 0U; word < NALLOC_CHUNK_CLAIM_WORDS; ++word) {
    snapshot->available_words[word] = atomic_load_explicit(
        &group->available_words[word], memory_order_relaxed);
    snapshot->available_count =
        (uint16_t)(snapshot->available_count +
                   nalloc_u64_population_count(
                       snapshot->available_words[word]));
  }
  return true;
}

bool nalloc_chunk_claim_group_is_canonical(
    const nalloc_chunk_claim_group *group) {
  nalloc_chunk_claim_snapshot snapshot;
  if (!nalloc_chunk_claim_group_snapshot_read(group, &snapshot)) {
    return false;
  }
  uint32_t expected_summary = 0U;
  for (uint8_t word = 0U; word < NALLOC_CHUNK_CLAIM_WORDS; ++word) {
    const uint64_t valid =
        nalloc_chunk_claim_valid_word(snapshot.chunk_count, word);
    if ((snapshot.available_words[word] & ~valid) != 0U) {
      return false;
    }
    if (snapshot.available_words[word] != 0U) {
      expected_summary |= UINT32_C(1) << word;
    }
  }
  return snapshot.nonempty_word_mask == expected_summary;
}
