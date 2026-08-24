#include "test-support/bitmap_records.h"

typedef struct {
  nalloc_local_bitmap local;
  nalloc_remote_bitmap remote;
} nalloc_test_bitmap_record_pair;

_Static_assert(sizeof(nalloc_test_bitmap_record_pair) ==
                   2U * NALLOC_CACHE_LINE_BYTES,
               "test fixture records must occupy separate cache lines");

static nalloc_test_bitmap_record_pair records[NALLOC_TEST_BITMAP_RECORD_COUNT];

bool nalloc_test_bitmap_records_reset(uint32_t record_index,
                                      uint16_t slot_count,
                                      bool initially_available) {
  if (record_index >= NALLOC_TEST_BITMAP_RECORD_COUNT ||
      !nalloc_local_bitmap_initialize(&records[record_index].local, slot_count,
                                      initially_available)) {
    return false;
  }
  nalloc_remote_bitmap_initialize(&records[record_index].remote);
  return true;
}

nalloc_local_bitmap *nalloc_test_local_bitmap(uint32_t record_index) {
  return record_index < NALLOC_TEST_BITMAP_RECORD_COUNT
             ? &records[record_index].local
             : NULL;
}

nalloc_remote_bitmap *nalloc_test_remote_bitmap(uint32_t record_index) {
  return record_index < NALLOC_TEST_BITMAP_RECORD_COUNT
             ? &records[record_index].remote
             : NULL;
}
