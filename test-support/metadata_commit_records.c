#include "test-support/metadata_commit_records.h"

#include <stdatomic.h>

static NALLOC_ALIGNAS(64) nalloc_metadata_commit_record
    records[NALLOC_TEST_METADATA_COMMIT_RECORD_COUNT];

bool nalloc_test_metadata_commit_record_reset(uint32_t record_index) {
  return record_index < NALLOC_TEST_METADATA_COMMIT_RECORD_COUNT &&
         nalloc_metadata_commit_initialize(&records[record_index]);
}

nalloc_metadata_commit_record *
nalloc_test_metadata_commit_record(uint32_t record_index) {
  return record_index < NALLOC_TEST_METADATA_COMMIT_RECORD_COUNT
             ? &records[record_index]
             : NULL;
}

size_t nalloc_test_metadata_commit_record_size(void) {
  return sizeof(nalloc_metadata_commit_record);
}

size_t nalloc_test_metadata_commit_record_alignment(void) {
  return _Alignof(nalloc_metadata_commit_record);
}

// Fixture index and raw encoded state deliberately retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_metadata_commit_force_raw(uint32_t record_index,
                                           uint64_t raw) {
  nalloc_metadata_commit_record *const record =
      nalloc_test_metadata_commit_record(record_index);
  if (record == NULL) {
    return false;
  }
  atomic_store_explicit(&record->word, raw, memory_order_relaxed);
  return true;
}
