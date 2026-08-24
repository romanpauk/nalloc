#include "test-support/chunk_lifecycle_records.h"

#include <stdatomic.h>

static NALLOC_ALIGNAS(64) nalloc_chunk_lifecycle_record
    records[NALLOC_TEST_CHUNK_LIFECYCLE_RECORD_COUNT];

bool nalloc_test_chunk_lifecycle_record_reset(uint32_t record_index) {
  return record_index < NALLOC_TEST_CHUNK_LIFECYCLE_RECORD_COUNT &&
         nalloc_chunk_lifecycle_initialize(&records[record_index]);
}

nalloc_chunk_lifecycle_record *
nalloc_test_chunk_lifecycle_record(uint32_t record_index) {
  return record_index < NALLOC_TEST_CHUNK_LIFECYCLE_RECORD_COUNT
             ? &records[record_index]
             : NULL;
}

size_t nalloc_test_chunk_lifecycle_record_size(void) {
  return sizeof(nalloc_chunk_lifecycle_record);
}

size_t nalloc_test_chunk_lifecycle_record_alignment(void) {
  return _Alignof(nalloc_chunk_lifecycle_record);
}

// Fixture index and raw encoded state deliberately retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_chunk_lifecycle_force_raw(uint32_t record_index,
                                           uint64_t raw) {
  nalloc_chunk_lifecycle_record *const record =
      nalloc_test_chunk_lifecycle_record(record_index);
  if (record == NULL) {
    return false;
  }
  atomic_store_explicit(&record->word, raw, memory_order_relaxed);
  return true;
}

bool nalloc_test_chunk_lifecycle_load_raw(uint32_t record_index,
                                          uint64_t *raw) {
  nalloc_chunk_lifecycle_record *const record =
      nalloc_test_chunk_lifecycle_record(record_index);
  if (record == NULL || raw == NULL) {
    return false;
  }
  *raw = atomic_load_explicit(&record->word, memory_order_relaxed);
  return true;
}
