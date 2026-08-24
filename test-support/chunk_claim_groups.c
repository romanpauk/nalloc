#include "test-support/chunk_claim_groups.h"

#include <stdatomic.h>

static nalloc_chunk_claim_group groups[NALLOC_TEST_CHUNK_CLAIM_GROUP_COUNT];
static nalloc_chunk_claim_directory directory;

bool nalloc_test_chunk_claim_group_reset(uint32_t group_index,
                                         nalloc_chunk_id first_chunk,
                                         uint16_t chunk_count) {
  return group_index < NALLOC_TEST_CHUNK_CLAIM_GROUP_COUNT &&
         nalloc_chunk_claim_group_initialize(&groups[group_index], first_chunk,
                                             chunk_count);
}

nalloc_chunk_claim_group *nalloc_test_chunk_claim_group(uint32_t group_index) {
  return group_index < NALLOC_TEST_CHUNK_CLAIM_GROUP_COUNT
             ? &groups[group_index]
             : NULL;
}

nalloc_chunk_claim_group *nalloc_test_chunk_claim_groups(void) {
  return groups;
}

size_t nalloc_test_chunk_claim_group_size(void) {
  return sizeof(nalloc_chunk_claim_group);
}

size_t nalloc_test_chunk_claim_group_alignment(void) {
  return _Alignof(nalloc_chunk_claim_group);
}

bool nalloc_test_chunk_claim_directory_reset(uint32_t first_group,
                                             uint32_t group_count) {
  return nalloc_chunk_claim_directory_initialize(&directory, first_group,
                                                 group_count);
}

nalloc_chunk_claim_directory *nalloc_test_chunk_claim_directory(void) {
  return &directory;
}

size_t nalloc_test_chunk_claim_directory_size(void) {
  return sizeof(nalloc_chunk_claim_directory);
}

size_t nalloc_test_chunk_claim_directory_alignment(void) {
  return _Alignof(nalloc_chunk_claim_directory);
}

bool nalloc_test_chunk_claim_directory_clear_word_summary(uint16_t word) {
  if (word >= directory.word_count) {
    return false;
  }
  const uint8_t summary_word = (uint8_t)(word / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (word % UINT16_C(64));
  (void)atomic_fetch_and_explicit(&directory.nonempty_word_words[summary_word],
                                  ~bit, memory_order_relaxed);
  return true;
}

bool nalloc_test_chunk_claim_directory_clear_all_hints(void) {
  for (uint16_t word = 0U; word < NALLOC_CHUNK_CLAIM_DIRECTORY_WORDS; ++word) {
    atomic_store_explicit(&directory.available_group_words[word], UINT64_C(0),
                          memory_order_relaxed);
  }
  for (uint8_t word = 0U; word < NALLOC_CHUNK_CLAIM_DIRECTORY_SUMMARY_WORDS;
       ++word) {
    atomic_store_explicit(&directory.nonempty_word_words[word], UINT64_C(0),
                          memory_order_relaxed);
  }
  return true;
}

bool nalloc_test_chunk_claim_leaf_only_release(uint32_t group_index,
                                               nalloc_chunk_id chunk) {
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(group_index);
  if (group == NULL || chunk.value < group->first_chunk.value) {
    return false;
  }
  const uint32_t local = chunk.value - group->first_chunk.value;
  if (local >= group->chunk_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(local / UINT32_C(64));
  const uint64_t bit = UINT64_C(1) << (local % UINT32_C(64));
  return (atomic_fetch_or_explicit(&group->available_words[word], bit,
                                   memory_order_release) &
          bit) == 0U;
}

// Fixture index and compact word index intentionally retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_chunk_claim_summary_only_publish(uint32_t group_index,
                                                  uint8_t word) {
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(group_index);
  if (group == NULL || word >= group->word_count) {
    return false;
  }
  (void)atomic_fetch_or_explicit(&group->nonempty_word_mask,
                                 UINT32_C(1) << word, memory_order_relaxed);
  return true;
}
