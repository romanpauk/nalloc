#include "test-support/large_head_records.h"

#include <stdatomic.h>
#include <string.h>

static NALLOC_ALIGNAS(64)
    nalloc_large_head_record records[NALLOC_TEST_LARGE_HEAD_RECORD_COUNT];

bool nalloc_test_large_head_record_reset(uint32_t record_index) {
  return record_index < NALLOC_TEST_LARGE_HEAD_RECORD_COUNT &&
         nalloc_large_head_initialize(&records[record_index]);
}

// Fixture bounds deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_large_head_record_range_reset(uint32_t first_record,
                                               uint32_t record_count) {
  return first_record < NALLOC_TEST_LARGE_HEAD_RECORD_COUNT &&
         record_count != 0U &&
         record_count <= NALLOC_TEST_LARGE_HEAD_RECORD_COUNT - first_record &&
         nalloc_large_head_array_initialize(&records[first_record],
                                            record_count);
}

nalloc_large_head_record *nalloc_test_large_head_record(uint32_t record_index) {
  return record_index < NALLOC_TEST_LARGE_HEAD_RECORD_COUNT
             ? &records[record_index]
             : NULL;
}

size_t nalloc_test_large_head_record_size(void) {
  return sizeof(nalloc_large_head_record);
}

size_t nalloc_test_large_head_record_alignment(void) {
  return _Alignof(nalloc_large_head_record);
}

bool nalloc_test_large_head_force_available(
    uint32_t record_index, uint32_t generation, nalloc_large_zone_id zone,
    nalloc_large_head_physical physical) {
  nalloc_large_head_record *const record =
      nalloc_test_large_head_record(record_index);
  if (record == NULL || generation == 0U ||
      !nalloc_large_zone_id_is_valid(zone) ||
      zone.value >= NALLOC_LARGE_ZONE_COUNT) {
    return false;
  }
  record->requested_size = 0U;
  record->committed_pages = physical.committed_pages;
  record->numa_node = physical.numa_node;
  record->alignment_shift = 0U;
  record->zone = zone;
  record->flags = physical.flags;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
  atomic_store_explicit(&record->word,
                        (uint64_t)NALLOC_LARGE_HEAD_AVAILABLE |
                            ((uint64_t)generation << UINT32_C(3)) |
                            ((uint64_t)physical.committed_pages
                             << NALLOC_LARGE_HEAD_COMMITTED_PAGE_SHIFT),
                        memory_order_relaxed);
  return true;
}

bool nalloc_test_large_head_corrupt_requested_size(
    nalloc_large_head_record *record, uint32_t requested_size) {
  if (record == NULL) {
    return false;
  }
  record->requested_size = requested_size;
  return true;
}

bool nalloc_test_large_head_corrupt_word(nalloc_large_head_record *record,
                                         uint64_t raw) {
  if (record == NULL) {
    return false;
  }
  atomic_store_explicit(&record->word, raw, memory_order_relaxed);
  return true;
}
