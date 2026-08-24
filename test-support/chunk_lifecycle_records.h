#ifndef NALLOC_TEST_SUPPORT_CHUNK_LIFECYCLE_RECORDS_H
#define NALLOC_TEST_SUPPORT_CHUNK_LIFECYCLE_RECORDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/chunk_lifecycle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_CHUNK_LIFECYCLE_RECORD_COUNT UINT32_C(256)

bool nalloc_test_chunk_lifecycle_record_reset(uint32_t record_index);
nalloc_chunk_lifecycle_record *
nalloc_test_chunk_lifecycle_record(uint32_t record_index);
size_t nalloc_test_chunk_lifecycle_record_size(void);
size_t nalloc_test_chunk_lifecycle_record_alignment(void);

/* Quiescent corruption/generation-boundary hooks; never linked into production
 * consumers. */
// Fixture index and raw encoded state deliberately retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_chunk_lifecycle_force_raw(uint32_t record_index, uint64_t raw);
bool nalloc_test_chunk_lifecycle_load_raw(uint32_t record_index, uint64_t *raw);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
