#include "test-support/run_head_records.h"

#include <stdatomic.h>

static NALLOC_ALIGNAS(64)
    nalloc_run_head_record records[NALLOC_TEST_RUN_HEAD_RECORD_COUNT];

bool nalloc_test_run_head_record_reset(uint32_t record_index) {
  return record_index < NALLOC_TEST_RUN_HEAD_RECORD_COUNT &&
         nalloc_run_head_initialize(&records[record_index]);
}

// Fixture bounds deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_run_head_record_range_reset(uint32_t first_record,
                                             uint32_t record_count) {
  return first_record < NALLOC_TEST_RUN_HEAD_RECORD_COUNT &&
         record_count != 0U &&
         record_count <= NALLOC_TEST_RUN_HEAD_RECORD_COUNT - first_record &&
         nalloc_run_head_array_initialize(&records[first_record], record_count);
}

nalloc_run_head_record *nalloc_test_run_head_record(uint32_t record_index) {
  return record_index < NALLOC_TEST_RUN_HEAD_RECORD_COUNT
             ? &records[record_index]
             : NULL;
}

size_t nalloc_test_run_head_record_size(void) {
  return sizeof(nalloc_run_head_record);
}

size_t nalloc_test_run_head_record_alignment(void) {
  return _Alignof(nalloc_run_head_record);
}

// Fixture index and raw state deliberately retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_run_head_force_raw(uint32_t record_index, uint64_t raw) {
  nalloc_run_head_record *const record =
      nalloc_test_run_head_record(record_index);
  if (record == NULL) {
    return false;
  }
  atomic_store_explicit(&record->word, raw, memory_order_relaxed);
  return true;
}

bool nalloc_test_run_head_load_raw(uint32_t record_index, uint64_t *raw) {
  nalloc_run_head_record *const record =
      nalloc_test_run_head_record(record_index);
  if (record == NULL || raw == NULL) {
    return false;
  }
  *raw = atomic_load_explicit(&record->word, memory_order_relaxed);
  return true;
}

bool nalloc_test_run_head_corrupt_usable_size(nalloc_run_head_record *record,
                                              uint32_t usable_size) {
  if (record == NULL) {
    return false;
  }
  record->usable_size = usable_size;
  return true;
}
