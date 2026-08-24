#ifndef NALLOC_TEST_SUPPORT_BITMAP_RECORDS_H
#define NALLOC_TEST_SUPPORT_BITMAP_RECORDS_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/bitmap.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_BITMAP_RECORD_COUNT UINT32_C(8)

bool nalloc_test_bitmap_records_reset(uint32_t record_index,
                                      uint16_t slot_count,
                                      bool initially_available);
nalloc_local_bitmap *nalloc_test_local_bitmap(uint32_t record_index);
nalloc_remote_bitmap *nalloc_test_remote_bitmap(uint32_t record_index);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
