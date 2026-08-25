#ifndef NALLOC_TEST_SUPPORT_RUN_HEAD_RECORDS_H
#define NALLOC_TEST_SUPPORT_RUN_HEAD_RECORDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/run_head.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_RUN_HEAD_RECORD_COUNT UINT32_C(4096)

bool nalloc_test_run_head_record_reset(uint32_t record_index);
bool nalloc_test_run_head_record_range_reset(uint32_t first_record,
                                             uint32_t record_count);
nalloc_run_head_record *nalloc_test_run_head_record(uint32_t record_index);
size_t nalloc_test_run_head_record_size(void);
size_t nalloc_test_run_head_record_alignment(void);

/* Quiescent corruption/generation-boundary hooks. */
bool nalloc_test_run_head_force_raw(uint32_t record_index, uint64_t raw);
bool nalloc_test_run_head_load_raw(uint32_t record_index, uint64_t *raw);
bool nalloc_test_run_head_corrupt_usable_size(nalloc_run_head_record *record,
                                              uint32_t usable_size);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
