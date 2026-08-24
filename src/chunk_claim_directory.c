#include "nalloc/internal/chunk_claim_directory.h"

#include "nalloc/internal/bits.h"

static uint16_t nalloc_claim_directory_word_count(uint32_t group_count) {
  return (uint16_t)((group_count + UINT32_C(63)) / UINT32_C(64));
}

static uint8_t nalloc_claim_directory_summary_word_count(uint16_t word_count) {
  return (uint8_t)((word_count + UINT16_C(63)) / UINT16_C(64));
}

// Compact counts and indices deliberately retain their domain storage types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static uint64_t nalloc_claim_directory_valid_groups(uint32_t group_count,
                                                    uint16_t word) {
  const uint32_t first = (uint32_t)word * UINT32_C(64);
  return first < group_count
             ? nalloc_u64_low_bits((unsigned int)(group_count - first))
             : UINT64_C(0);
}

static uint64_t nalloc_claim_directory_valid_words(uint16_t word_count,
                                                   uint8_t summary_word) {
  const uint16_t first = (uint16_t)((uint16_t)summary_word * UINT16_C(64));
  return first < word_count
             ? nalloc_u64_low_bits((unsigned int)(word_count - first))
             : UINT64_C(0);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static bool nalloc_claim_directory_context_is_valid(
    const nalloc_chunk_claim_directory *directory, uint32_t group_count) {
  return directory != NULL && group_count != 0U &&
         group_count <= NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY &&
         (uint64_t)directory->first_group + group_count <=
             (uint64_t)UINT32_MAX / NALLOC_CHUNK_CLAIM_CAPACITY &&
         directory->group_count == group_count &&
         directory->word_count ==
             nalloc_claim_directory_word_count(group_count) &&
         directory->summary_word_count ==
             nalloc_claim_directory_summary_word_count(directory->word_count);
}

bool nalloc_chunk_claim_directory_atomics_are_lock_free(
    const nalloc_chunk_claim_directory *directory) {
  if (directory == NULL) {
    return false;
  }
  for (uint16_t word = 0U; word < NALLOC_CHUNK_CLAIM_DIRECTORY_WORDS; ++word) {
    if (!atomic_is_lock_free(&directory->available_group_words[word])) {
      return false;
    }
  }
  for (uint8_t word = 0U; word < NALLOC_CHUNK_CLAIM_DIRECTORY_SUMMARY_WORDS;
       ++word) {
    if (!atomic_is_lock_free(&directory->nonempty_word_words[word])) {
      return false;
    }
  }
  return true;
}

bool nalloc_chunk_claim_directory_initialize(
    nalloc_chunk_claim_directory *directory, uint32_t first_group,
    uint32_t group_count) {
  if (directory == NULL || group_count == 0U ||
      group_count > NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY ||
      (uint64_t)first_group + group_count >
          (uint64_t)UINT32_MAX / NALLOC_CHUNK_CLAIM_CAPACITY) {
    return false;
  }
  const uint16_t word_count = nalloc_claim_directory_word_count(group_count);
  const uint8_t summary_word_count =
      nalloc_claim_directory_summary_word_count(word_count);
  for (uint16_t word = 0U; word < NALLOC_CHUNK_CLAIM_DIRECTORY_WORDS; ++word) {
    atomic_init(&directory->available_group_words[word],
                nalloc_claim_directory_valid_groups(group_count, word));
  }
  for (uint8_t word = 0U; word < NALLOC_CHUNK_CLAIM_DIRECTORY_SUMMARY_WORDS;
       ++word) {
    atomic_init(&directory->nonempty_word_words[word],
                nalloc_claim_directory_valid_words(word_count, word));
  }
  directory->first_group = first_group;
  directory->group_count = group_count;
  directory->word_count = word_count;
  directory->summary_word_count = summary_word_count;
  directory->reserved = 0U;
  for (size_t index = 0U; index < sizeof(directory->padding); ++index) {
    directory->padding[index] = 0U;
  }
  return nalloc_chunk_claim_directory_atomics_are_lock_free(directory);
}

static void
nalloc_claim_directory_repair_word(nalloc_chunk_claim_directory *directory,
                                   uint16_t word) {
  const uint8_t summary_word = (uint8_t)(word / UINT16_C(64));
  const uint64_t summary_bit = UINT64_C(1)
                               << (unsigned int)(word % UINT16_C(64));
  (void)atomic_fetch_and_explicit(&directory->nonempty_word_words[summary_word],
                                  ~summary_bit, memory_order_relaxed);
  if (atomic_load_explicit(&directory->available_group_words[word],
                           memory_order_acquire) != 0U) {
    (void)atomic_fetch_or_explicit(
        &directory->nonempty_word_words[summary_word], summary_bit,
        memory_order_relaxed);
  }
}

static void
nalloc_claim_directory_mark_group(nalloc_chunk_claim_directory *directory,
                                  uint32_t group) {
  const uint16_t word = (uint16_t)(group / UINT32_C(64));
  const uint64_t bit = UINT64_C(1) << (group % UINT32_C(64));
  const uint64_t previous = atomic_fetch_or_explicit(
      &directory->available_group_words[word], bit, memory_order_relaxed);
  if (previous == 0U) {
    const uint8_t summary_word = (uint8_t)(word / UINT16_C(64));
    const uint64_t summary_bit = UINT64_C(1)
                                 << (unsigned int)(word % UINT16_C(64));
    (void)atomic_fetch_or_explicit(
        &directory->nonempty_word_words[summary_word], summary_bit,
        memory_order_relaxed);
  }
}

static void
nalloc_claim_directory_repair_group(nalloc_chunk_claim_directory *directory,
                                    nalloc_chunk_claim_group *group,
                                    uint32_t group_index) {
  const uint16_t word = (uint16_t)(group_index / UINT32_C(64));
  const uint64_t bit = UINT64_C(1) << (group_index % UINT32_C(64));
  (void)atomic_fetch_and_explicit(&directory->available_group_words[word], ~bit,
                                  memory_order_relaxed);
  if (nalloc_chunk_claim_group_has_available(group)) {
    nalloc_claim_directory_mark_group(directory, group_index);
  } else if (atomic_load_explicit(&directory->available_group_words[word],
                                  memory_order_acquire) == 0U) {
    nalloc_claim_directory_repair_word(directory, word);
  }
}

static bool
nalloc_claim_directory_find_in_words(nalloc_chunk_claim_directory *directory,
                                     uint32_t start_group, bool require_summary,
                                     uint32_t *group) {
  const uint16_t start_word = (uint16_t)(start_group / UINT32_C(64));
  const unsigned int start_bit = start_group % UINT32_C(64);
  for (uint16_t offset = 0U; offset < directory->word_count; ++offset) {
    const uint16_t word =
        (uint16_t)(((uint32_t)start_word + offset) % directory->word_count);
    if (require_summary) {
      const uint8_t summary_word = (uint8_t)(word / UINT16_C(64));
      const uint64_t summary_bit = UINT64_C(1)
                                   << (unsigned int)(word % UINT16_C(64));
      if ((atomic_load_explicit(&directory->nonempty_word_words[summary_word],
                                memory_order_relaxed) &
           summary_bit) == 0U) {
        continue;
      }
    }
    uint64_t candidates = atomic_load_explicit(
        &directory->available_group_words[word], memory_order_relaxed);
    if (offset == 0U) {
      candidates &= ~nalloc_u64_low_bits(start_bit);
    }
    if (candidates != 0U) {
      if (!require_summary) {
        const uint8_t summary_word = (uint8_t)(word / UINT16_C(64));
        const uint64_t summary_bit = UINT64_C(1)
                                     << (unsigned int)(word % UINT16_C(64));
        (void)atomic_fetch_or_explicit(
            &directory->nonempty_word_words[summary_word], summary_bit,
            memory_order_relaxed);
      }
      *group = (uint32_t)word * UINT32_C(64) +
               nalloc_u64_trailing_zeroes(candidates);
      return *group < directory->group_count;
    }
    if (require_summary) {
      nalloc_claim_directory_repair_word(directory, word);
    }
  }
  if (start_bit == 0U) {
    return false;
  }
  if (require_summary) {
    const uint8_t summary_word = (uint8_t)(start_word / UINT16_C(64));
    const uint64_t summary_bit = UINT64_C(1)
                                 << (unsigned int)(start_word % UINT16_C(64));
    if ((atomic_load_explicit(&directory->nonempty_word_words[summary_word],
                              memory_order_relaxed) &
         summary_bit) == 0U) {
      return false;
    }
  }
  uint64_t candidates = atomic_load_explicit(
      &directory->available_group_words[start_word], memory_order_relaxed);
  candidates &= nalloc_u64_low_bits(start_bit);
  if (candidates == 0U) {
    return false;
  }
  if (!require_summary) {
    const uint8_t summary_word = (uint8_t)(start_word / UINT16_C(64));
    const uint64_t summary_bit = UINT64_C(1)
                                 << (unsigned int)(start_word % UINT16_C(64));
    (void)atomic_fetch_or_explicit(
        &directory->nonempty_word_words[summary_word], summary_bit,
        memory_order_relaxed);
  }
  *group = (uint32_t)start_word * UINT32_C(64) +
           nalloc_u64_trailing_zeroes(candidates);
  return *group < directory->group_count;
}

nalloc_chunk_claim_directory_result nalloc_chunk_claim_directory_try_claim(
    nalloc_chunk_claim_directory *directory, nalloc_chunk_claim_group *groups,
    uint32_t group_count, uint32_t start_group, uint16_t start_local,
    uint32_t attempt_budget, nalloc_chunk_id *claimed_chunk,
    uint32_t *claimed_group) {
  if (!nalloc_claim_directory_context_is_valid(directory, group_count) ||
      groups == NULL || claimed_chunk == NULL || claimed_group == NULL ||
      start_group >= group_count ||
      start_local >= NALLOC_CHUNK_CLAIM_CAPACITY || attempt_budget == 0U) {
    return NALLOC_CHUNK_CLAIM_DIRECTORY_INVALID;
  }
  uint32_t cursor = start_group;
  const uint32_t attempt_limit =
      attempt_budget < NALLOC_CHUNK_CLAIM_DIRECTORY_ATTEMPT_MAX
          ? attempt_budget
          : NALLOC_CHUNK_CLAIM_DIRECTORY_ATTEMPT_MAX;
  for (uint32_t attempt = 0U; attempt < attempt_limit; ++attempt) {
    uint32_t candidate = 0U;
    if (!nalloc_claim_directory_find_in_words(directory, cursor, true,
                                              &candidate) &&
        !nalloc_claim_directory_find_in_words(directory, cursor, false,
                                              &candidate)) {
      return NALLOC_CHUNK_CLAIM_DIRECTORY_UNAVAILABLE;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    nalloc_chunk_claim_group *const group = &groups[candidate];
    const uint16_t local =
        start_local < group->chunk_count ? start_local : UINT16_C(0);
    if (nalloc_chunk_claim_group_try_claim(group, local, &chunk)) {
      *claimed_chunk = chunk;
      *claimed_group = candidate;
      return NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED;
    }
    nalloc_claim_directory_repair_group(directory, group, candidate);
    cursor = candidate + UINT32_C(1);
    if (cursor == group_count) {
      cursor = 0U;
    }
  }
  return NALLOC_CHUNK_CLAIM_DIRECTORY_UNAVAILABLE;
}

bool nalloc_chunk_claim_directory_release_checked(
    nalloc_chunk_claim_directory *directory, nalloc_chunk_claim_group *groups,
    uint32_t group_count, nalloc_chunk_id chunk) {
  if (!nalloc_claim_directory_context_is_valid(directory, group_count) ||
      groups == NULL || !nalloc_chunk_id_is_valid(chunk)) {
    return false;
  }
  const uint32_t absolute_group = chunk.value / NALLOC_CHUNK_CLAIM_CAPACITY;
  if (absolute_group < directory->first_group) {
    return false;
  }
  const uint32_t group = absolute_group - directory->first_group;
  if (group >= group_count) {
    return false;
  }
  const bool released =
      nalloc_chunk_claim_group_release_checked(&groups[group], chunk);
  if (released || nalloc_chunk_claim_group_has_available(&groups[group])) {
    nalloc_claim_directory_mark_group(directory, group);
  }
  return released;
}

bool nalloc_chunk_claim_directory_is_canonical(
    const nalloc_chunk_claim_directory *directory) {
  if (directory == NULL || !nalloc_claim_directory_context_is_valid(
                               directory, directory->group_count)) {
    return false;
  }
  for (uint16_t word = 0U; word < NALLOC_CHUNK_CLAIM_DIRECTORY_WORDS; ++word) {
    const uint64_t groups = atomic_load_explicit(
        &directory->available_group_words[word], memory_order_relaxed);
    if ((groups & ~nalloc_claim_directory_valid_groups(directory->group_count,
                                                       word)) != 0U) {
      return false;
    }
    const uint8_t summary_word = (uint8_t)(word / UINT16_C(64));
    const uint64_t summary_bit = UINT64_C(1)
                                 << (unsigned int)(word % UINT16_C(64));
    const uint64_t summary = atomic_load_explicit(
        &directory->nonempty_word_words[summary_word], memory_order_relaxed);
    if (((summary & summary_bit) != 0U) != (groups != 0U)) {
      return false;
    }
  }
  return true;
}
