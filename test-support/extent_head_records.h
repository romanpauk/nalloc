#ifndef NALLOC_TEST_SUPPORT_EXTENT_HEAD_RECORDS_H
#define NALLOC_TEST_SUPPORT_EXTENT_HEAD_RECORDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/extent_head.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_EXTENT_HEAD_RECORD_COUNT UINT32_C(4096)

bool nalloc_test_extent_head_record_reset(uint32_t record_index);
bool nalloc_test_extent_head_record_range_reset(uint32_t first_record,
                                               uint32_t record_count);
nalloc_extent_head_record *nalloc_test_extent_head_record(uint32_t record_index);
size_t nalloc_test_extent_head_record_size(void);
size_t nalloc_test_extent_head_record_alignment(void);

/* Quiescent generation-boundary and corruption hooks. */
bool nalloc_test_extent_head_force_available(
    uint32_t record_index, uint32_t generation, nalloc_extent_class_id extent_class,
    nalloc_extent_head_physical physical);
bool nalloc_test_extent_head_corrupt_requested_size(
    nalloc_extent_head_record *record, uint32_t requested_size);
bool nalloc_test_extent_head_corrupt_word(nalloc_extent_head_record *record,
                                         uint64_t raw);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
