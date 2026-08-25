#ifndef NALLOC_INTERNAL_CHUNK_CLAIM_H
#define NALLOC_INTERNAL_CHUNK_CLAIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/atomic_slot_claim.h"

#include "nalloc/internal/base.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_CHUNK_CLAIM_CAPACITY NALLOC_ATOMIC_SLOT_CLAIM_CAPACITY
#define NALLOC_CHUNK_CLAIM_WORDS NALLOC_ATOMIC_SLOT_CLAIM_WORDS
#define NALLOC_CHUNK_CLAIM_GROUP_BYTES ((size_t)UINT32_C(64))

#if defined(__cplusplus)
typedef struct nalloc_chunk_claim_group nalloc_chunk_claim_group;
#else
typedef nalloc_atomic_slot_claim_word nalloc_chunk_claim_atomic_word;
typedef nalloc_atomic_slot_claim_summary nalloc_chunk_claim_atomic_summary;

typedef struct nalloc_chunk_claim_group {
  NALLOC_ALIGNAS(64)
  nalloc_chunk_claim_atomic_word available_words[NALLOC_CHUNK_CLAIM_WORDS];
  nalloc_chunk_claim_atomic_summary nonempty_word_mask;
  nalloc_chunk_id first_chunk;
  uint16_t chunk_count;
  uint8_t word_count;
  uint8_t reserved;
  uint8_t padding[20];
} nalloc_chunk_claim_group;

_Static_assert(sizeof(nalloc_chunk_claim_group) ==
                   NALLOC_CHUNK_CLAIM_GROUP_BYTES,
               "chunk claim group must occupy one cache line");
_Static_assert(_Alignof(nalloc_chunk_claim_group) == NALLOC_CACHE_LINE_BYTES,
               "chunk claim group must be cache-line aligned");
_Static_assert(sizeof(nalloc_chunk_claim_atomic_word) == sizeof(uint64_t),
               "chunk claim leaf atomics must remain compact");
_Static_assert(sizeof(nalloc_chunk_claim_atomic_summary) == sizeof(uint32_t),
               "chunk claim summary atomic must remain compact");
#endif

typedef struct {
  uint64_t available_words[NALLOC_CHUNK_CLAIM_WORDS];
  nalloc_chunk_id first_chunk;
  uint16_t chunk_count;
  uint16_t available_count;
  uint32_t nonempty_word_mask;
  uint8_t word_count;
} nalloc_chunk_claim_snapshot;

/* Initialization is single-threaded. Groups begin at a 256-chunk boundary. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_claim_group_initialize(nalloc_chunk_claim_group *group,
                                    nalloc_chunk_id first_chunk,
                                    uint16_t chunk_count);

/* Search wraps once from start_local. Failure may be transient under concurrent
 * mutation; callers try another group or retry after observed progress. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_claim_group_try_claim(nalloc_chunk_claim_group *group,
                                   uint16_t start_local,
                                   nalloc_chunk_id *claimed_chunk);

/* Publishes prior chunk-record retirement before making the chunk claimable. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_claim_group_release_checked(nalloc_chunk_claim_group *group,
                                         nalloc_chunk_id chunk);

/* Advisory parent structures use this acquire snapshot only while repairing a
 * cleared hint. False is authoritative only for the observed instant. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_claim_group_has_available(const nalloc_chunk_claim_group *group);

/* Snapshot/canonical inspection requires external quiescence. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_claim_group_snapshot_read(const nalloc_chunk_claim_group *group,
                                       nalloc_chunk_claim_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_claim_group_is_canonical(const nalloc_chunk_claim_group *group);
bool nalloc_chunk_claim_group_atomics_are_lock_free(
    const nalloc_chunk_claim_group *group);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
