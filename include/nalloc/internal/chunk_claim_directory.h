#ifndef NALLOC_INTERNAL_CHUNK_CLAIM_DIRECTORY_H
#define NALLOC_INTERNAL_CHUNK_CLAIM_DIRECTORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus)
#include <stdatomic.h>
#endif

#include "nalloc/internal/base.h"
#include "nalloc/internal/chunk_claim.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY UINT32_C(32768)
#define NALLOC_CHUNK_CLAIM_DIRECTORY_WORDS UINT16_C(512)
#define NALLOC_CHUNK_CLAIM_DIRECTORY_SUMMARY_WORDS UINT8_C(8)
#define NALLOC_CHUNK_CLAIM_DIRECTORY_BYTES ((size_t)UINT32_C(4224))
#define NALLOC_CHUNK_CLAIM_DIRECTORY_ATTEMPT_MAX UINT32_C(8)

#if defined(__cplusplus)
typedef struct nalloc_chunk_claim_directory nalloc_chunk_claim_directory;
#else
typedef _Atomic uint64_t nalloc_chunk_claim_directory_atomic_word;

typedef struct nalloc_chunk_claim_directory {
  NALLOC_ALIGNAS(64)
  nalloc_chunk_claim_directory_atomic_word
      available_group_words[NALLOC_CHUNK_CLAIM_DIRECTORY_WORDS];
  nalloc_chunk_claim_directory_atomic_word
      nonempty_word_words[NALLOC_CHUNK_CLAIM_DIRECTORY_SUMMARY_WORDS];
  uint32_t first_group;
  uint32_t group_count;
  uint16_t word_count;
  uint8_t summary_word_count;
  uint8_t reserved;
  uint8_t padding[52];
} nalloc_chunk_claim_directory;

_Static_assert(sizeof(nalloc_chunk_claim_directory) ==
                   NALLOC_CHUNK_CLAIM_DIRECTORY_BYTES,
               "claim directory has a fixed production footprint");
_Static_assert(_Alignof(nalloc_chunk_claim_directory) ==
                   NALLOC_CACHE_LINE_BYTES,
               "claim directory leaves begin on a cache line");
#endif

typedef uint8_t nalloc_chunk_claim_directory_result;

#define NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED UINT8_C(0)
#define NALLOC_CHUNK_CLAIM_DIRECTORY_UNAVAILABLE UINT8_C(1)
#define NALLOC_CHUNK_CLAIM_DIRECTORY_INVALID UINT8_C(2)

/* Initialization is single-threaded. Every represented group initially has a
 * positive advisory bit; the corresponding groups are initialized separately.
 */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_claim_directory_initialize(nalloc_chunk_claim_directory *directory,
                                        uint32_t first_group,
                                        uint32_t group_count);

/* Tries at most min(attempt_budget, ATTEMPT_MAX) group claims and never waits
 * for another thread. Advisory summaries are repaired from their children. */
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_claim_directory_result
nalloc_chunk_claim_directory_try_claim(
    nalloc_chunk_claim_directory *directory, nalloc_chunk_claim_group *groups,
    uint32_t group_count, uint32_t start_group, uint16_t start_local,
    uint32_t attempt_budget, nalloc_chunk_id *claimed_chunk,
    uint32_t *claimed_group);

/* Publishes group availability only after the group's release store. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_chunk_claim_directory_release_checked(
    nalloc_chunk_claim_directory *directory, nalloc_chunk_claim_group *groups,
    uint32_t group_count, nalloc_chunk_id chunk);

bool nalloc_chunk_claim_directory_atomics_are_lock_free(
    const nalloc_chunk_claim_directory *directory);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_chunk_claim_directory_is_canonical(
    const nalloc_chunk_claim_directory *directory);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
