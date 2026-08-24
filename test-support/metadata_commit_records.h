#ifndef NALLOC_TEST_SUPPORT_METADATA_COMMIT_RECORDS_H
#define NALLOC_TEST_SUPPORT_METADATA_COMMIT_RECORDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/metadata_commit.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_METADATA_COMMIT_RECORD_COUNT UINT32_C(256)

bool nalloc_test_metadata_commit_record_reset(uint32_t record_index);
nalloc_metadata_commit_record *
nalloc_test_metadata_commit_record(uint32_t record_index);
size_t nalloc_test_metadata_commit_record_size(void);
size_t nalloc_test_metadata_commit_record_alignment(void);

/* Quiescent corruption/generation-boundary hooks; never linked into production
 * consumers. */
// Fixture index and raw encoded state deliberately retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_metadata_commit_force_raw(uint32_t record_index, uint64_t raw);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
