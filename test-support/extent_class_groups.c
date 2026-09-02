#include "test-support/extent_class_groups.h"

#include <stdatomic.h>

static nalloc_extent_class_group groups[NALLOC_TEST_EXTENT_CLASS_GROUP_COUNT];

bool nalloc_test_extent_class_group_reset(uint32_t group_index,
                                        nalloc_extent_class_id extent_class,
                                        nalloc_chunk_id first_chunk,
                                        uint16_t extent_count) {
  return group_index < NALLOC_TEST_EXTENT_CLASS_GROUP_COUNT &&
         nalloc_extent_class_group_initialize(&groups[group_index], extent_class,
                                            first_chunk, extent_count);
}

nalloc_extent_class_group *nalloc_test_extent_class_group(uint32_t group_index) {
  return group_index < NALLOC_TEST_EXTENT_CLASS_GROUP_COUNT ? &groups[group_index]
                                                          : NULL;
}

size_t nalloc_test_extent_class_group_size(void) {
  return sizeof(nalloc_extent_class_group);
}

size_t nalloc_test_extent_class_group_alignment(void) {
  return _Alignof(nalloc_extent_class_group);
}

bool nalloc_test_extent_class_leaf_only_release(uint32_t group_index,
                                              nalloc_extent_id extent) {
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(group_index);
  if (group == NULL || !nalloc_extent_id_is_valid(extent) ||
      extent.value >= group->extent_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(extent.value / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (extent.value % UINT16_C(64));
  return (atomic_fetch_or_explicit(&group->available_words[word], bit,
                                   memory_order_release) &
          bit) == 0U;
}

// Fixture index and compact word index intentionally retain their domains.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_extent_class_summary_only_publish(uint32_t group_index,
                                                 uint8_t word) {
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(group_index);
  if (group == NULL || word >= group->word_count) {
    return false;
  }
  (void)atomic_fetch_or_explicit(&group->nonempty_word_mask,
                                 UINT32_C(1) << word, memory_order_relaxed);
  return true;
}

bool nalloc_test_extent_class_set_searched(uint32_t group_index,
                                         uint32_t searched) {
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(group_index);
  if (group == NULL) {
    return false;
  }
  atomic_store_explicit(&group->searched, searched, memory_order_relaxed);
  return true;
}
