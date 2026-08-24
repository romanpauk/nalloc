#include "test-support/owner_registry_records.h"

#include <stdatomic.h>

static NALLOC_ALIGNAS(64) nalloc_owner_registry_record
    records[NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT];

bool nalloc_test_owner_registry_record_reset(uint16_t record_index) {
  return record_index < NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT &&
         nalloc_owner_registry_initialize(&records[record_index]);
}

// Fixture bounds deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_owner_registry_record_range_reset(uint16_t first_record,
                                                   uint16_t record_count) {
  if (first_record >= NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT ||
      record_count == 0U ||
      record_count > NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT - first_record) {
    return false;
  }
  for (uint16_t index = first_record;
       index < (uint16_t)(first_record + record_count); ++index) {
    (void)nalloc_owner_registry_initialize(&records[index]);
  }
  return true;
}

nalloc_owner_registry_record *
nalloc_test_owner_registry_record(uint16_t record_index) {
  return record_index < NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT
             ? &records[record_index]
             : NULL;
}

size_t nalloc_test_owner_registry_record_size(void) {
  return sizeof(nalloc_owner_registry_record);
}

size_t nalloc_test_owner_registry_record_alignment(void) {
  return _Alignof(nalloc_owner_registry_record);
}

// Fixture index and raw state deliberately retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_owner_registry_force_control(uint16_t record_index,
                                              uint64_t raw) {
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(record_index);
  if (record == NULL) {
    return false;
  }
  atomic_store_explicit(&record->control, raw, memory_order_relaxed);
  return true;
}

// Fixture index and raw state deliberately retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_owner_registry_force_queue(uint16_t record_index,
                                            uint64_t raw) {
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(record_index);
  if (record == NULL) {
    return false;
  }
  atomic_store_explicit(&record->returned_runs, raw, memory_order_relaxed);
  return true;
}

bool nalloc_test_owner_registry_load_queue(uint16_t record_index,
                                           uint64_t *raw) {
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(record_index);
  if (record == NULL || raw == NULL) {
    return false;
  }
  *raw = atomic_load_explicit(&record->returned_runs, memory_order_relaxed);
  return true;
}
