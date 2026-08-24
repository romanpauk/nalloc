#include "test-support/chunk_claim_groups.h"

#include <stdatomic.h>

static nalloc_chunk_claim_group groups[NALLOC_TEST_CHUNK_CLAIM_GROUP_COUNT];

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

size_t nalloc_test_chunk_claim_group_size(void) {
  return sizeof(nalloc_chunk_claim_group);
}

size_t nalloc_test_chunk_claim_group_alignment(void) {
  return _Alignof(nalloc_chunk_claim_group);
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
