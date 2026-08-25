#ifndef NALLOC_INTERNAL_LARGE_ZONE_H
#define NALLOC_INTERNAL_LARGE_ZONE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/atomic_slot_claim.h"
#include "nalloc/internal/base.h"
#include "nalloc/internal/generated/large_zones.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_LARGE_ZONE_GROUP_CAPACITY NALLOC_ATOMIC_SLOT_CLAIM_CAPACITY
#define NALLOC_LARGE_ZONE_GROUP_WORDS NALLOC_ATOMIC_SLOT_CLAIM_WORDS
#define NALLOC_LARGE_ZONE_GROUP_BYTES ((size_t)UINT32_C(64))
#define NALLOC_LARGE_ZONE_PAGE_ID_CHUNK_LIMIT                                  \
  (UINT32_C(1) << (UINT32_C(32) - NALLOC_CHUNK_PAGE_SHIFT))

typedef struct {
  uint32_t usable_pages;
  uint16_t stride_chunks;
  uint16_t reserved;
} nalloc_large_zone_record;

extern const nalloc_large_zone_record
    nalloc_large_zone_records[NALLOC_LARGE_ZONE_COUNT];

#if defined(__cplusplus)
typedef struct nalloc_large_zone_group nalloc_large_zone_group;
#else
typedef struct nalloc_large_zone_group {
  NALLOC_ALIGNAS(64)
  nalloc_atomic_slot_claim_word available_words[NALLOC_LARGE_ZONE_GROUP_WORDS];
  nalloc_atomic_slot_claim_summary nonempty_word_mask;
  nalloc_chunk_id first_chunk;
  uint16_t extent_count;
  uint16_t stride_chunks;
  nalloc_large_zone_id zone;
  uint8_t word_count;
  uint16_t reserved;
  uint8_t padding[16];
} nalloc_large_zone_group;

_Static_assert(sizeof(nalloc_large_zone_record) ==
                   NALLOC_LARGE_ZONE_RECORD_BYTES,
               "large-zone records must remain compact");
_Static_assert(sizeof(nalloc_large_zone_group) == NALLOC_LARGE_ZONE_GROUP_BYTES,
               "large-zone groups must occupy one cache line");
_Static_assert(_Alignof(nalloc_large_zone_group) == NALLOC_CACHE_LINE_BYTES,
               "large-zone groups must be cache-line aligned");
#endif

typedef struct {
  uint64_t available_words[NALLOC_LARGE_ZONE_GROUP_WORDS];
  nalloc_chunk_id first_chunk;
  uint16_t extent_count;
  uint16_t available_count;
  uint16_t stride_chunks;
  uint32_t nonempty_word_mask;
  nalloc_large_zone_id zone;
  uint8_t word_count;
} nalloc_large_zone_snapshot;

static inline const nalloc_large_zone_record *
nalloc_large_zone_record_for(nalloc_large_zone_id zone) {
  return &nalloc_large_zone_records[zone.value];
}

static inline size_t
nalloc_large_zone_usable_bytes(const nalloc_large_zone_record *record) {
  return (size_t)record->usable_pages * (size_t)NALLOC_LARGE_ZONE_PAGE_BYTES;
}

static inline size_t
nalloc_large_zone_stride_bytes(const nalloc_large_zone_record *record) {
  return (size_t)record->stride_chunks * (size_t)NALLOC_LARGE_ZONE_CHUNK_PAGES *
         (size_t)NALLOC_LARGE_ZONE_PAGE_BYTES;
}

NALLOC_NOINLINE NALLOC_COLD const nalloc_large_zone_record *
nalloc_large_zone_record_checked(nalloc_large_zone_id zone);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_zone_record_is_canonical(nalloc_large_zone_id zone,
                                      const nalloc_large_zone_record *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_zone_map_checked(size_t size, size_t alignment,
                              nalloc_large_zone_id *zone);

/* Initialization is exclusive. One authoritative bit claims one complete
 * equal-stride extent; no partial multiword run is ever published. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_large_zone_group_initialize(
    nalloc_large_zone_group *group, nalloc_large_zone_id zone,
    nalloc_chunk_id first_chunk, uint16_t extent_count);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_large_zone_group_try_claim(
    nalloc_large_zone_group *group, nalloc_extent_id start_extent,
    nalloc_extent_id *claimed_extent, nalloc_page_id *anchor_page);
/* Publishes prior descriptor/head retirement before the extent becomes
 * claimable again. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_zone_group_release_checked(nalloc_large_zone_group *group,
                                        nalloc_page_id anchor_page);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_zone_group_extent_for_anchor(const nalloc_large_zone_group *group,
                                          nalloc_page_id anchor_page,
                                          nalloc_extent_id *extent);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_zone_group_snapshot_read(const nalloc_large_zone_group *group,
                                      nalloc_large_zone_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_zone_group_is_canonical(const nalloc_large_zone_group *group);
bool nalloc_large_zone_group_atomics_are_lock_free(
    const nalloc_large_zone_group *group);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
