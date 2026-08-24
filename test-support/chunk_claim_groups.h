#ifndef NALLOC_TEST_SUPPORT_CHUNK_CLAIM_GROUPS_H
#define NALLOC_TEST_SUPPORT_CHUNK_CLAIM_GROUPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/chunk_claim.h"
#include "nalloc/internal/chunk_claim_directory.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_CHUNK_CLAIM_GROUP_COUNT UINT32_C(64)

bool nalloc_test_chunk_claim_group_reset(uint32_t group_index,
                                         nalloc_chunk_id first_chunk,
                                         uint16_t chunk_count);
nalloc_chunk_claim_group *nalloc_test_chunk_claim_group(uint32_t group_index);
nalloc_chunk_claim_group *nalloc_test_chunk_claim_groups(void);
size_t nalloc_test_chunk_claim_group_size(void);
size_t nalloc_test_chunk_claim_group_alignment(void);

bool nalloc_test_chunk_claim_directory_reset(uint32_t first_group,
                                             uint32_t group_count);
nalloc_chunk_claim_directory *nalloc_test_chunk_claim_directory(void);
size_t nalloc_test_chunk_claim_directory_size(void);
size_t nalloc_test_chunk_claim_directory_alignment(void);

/* Quiescent hook models a parent summary with a stale negative bit. */
bool nalloc_test_chunk_claim_directory_clear_word_summary(uint16_t word);
bool nalloc_test_chunk_claim_directory_clear_all_hints(void);

/* Quiescent test hooks model a releaser paused between its leaf and summary
 * operations. They are not linked into production consumers. */
bool nalloc_test_chunk_claim_leaf_only_release(uint32_t group_index,
                                               nalloc_chunk_id chunk);
// Fixture index and compact word index intentionally retain their domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_chunk_claim_summary_only_publish(uint32_t group_index,
                                                  uint8_t word);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
