#ifndef NALLOC_INTERNAL_PAGE_POOL_H
#define NALLOC_INTERNAL_PAGE_POOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus)
#include <stdatomic.h>
#endif

#include "nalloc/internal/base.h"
#include "nalloc/internal/chunk_directory.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/hierarchical_bitmap.h"
#include "nalloc/internal/id.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_PAGE_POOL_SHARD_BYTES ((size_t)UINT32_C(768))
#define NALLOC_PAGE_POOL_MAX_PAGE_SIZE                                         \
  ((size_t)NALLOC_CHUNK_DIRECTORY_CAPACITY * (size_t)NALLOC_CHUNK_PAGES *      \
   NALLOC_DESCRIPTOR_BYTES)

#if defined(__cplusplus)
static_assert(NALLOC_CHUNK_DIRECTORY_CAPACITY ==
              NALLOC_GEOMETRY_CHUNK_RECORD_GROUP);
#else
_Static_assert(NALLOC_CHUNK_DIRECTORY_CAPACITY ==
                   NALLOC_GEOMETRY_CHUNK_RECORD_GROUP,
               "directory and record group geometry must agree");
#endif

typedef struct {
  uint16_t open_chunks;
  uint16_t committed_descriptor_pages;
  uint16_t committed_chunk_record_pages;
  uint16_t reserved;
  uint32_t available_pages;
  uint32_t allocated_pages;
  size_t committed_metadata_bytes;
} nalloc_page_pool_shard_snapshot;

#if defined(__cplusplus)
typedef uint32_t nalloc_page_pool_lock_word;
#else
typedef _Atomic uint32_t nalloc_page_pool_lock_word;
#endif

typedef struct {
  NALLOC_ALIGNAS(64) nalloc_page_pool_lock_word lock_state;
  uint8_t lock_padding[60];
  nalloc_chunk_directory directory;
  nalloc_hierarchical_bitmap committed_descriptor_pages;
  uint8_t committed_chunk_record_page_mask;
  uint8_t tracking_padding[23];
} nalloc_page_pool_shard;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_page_pool_shard) == NALLOC_PAGE_POOL_SHARD_BYTES);
static_assert(alignof(nalloc_page_pool_shard) == NALLOC_CACHE_LINE_BYTES);
#else
_Static_assert(sizeof(nalloc_page_pool_shard) == NALLOC_PAGE_POOL_SHARD_BYTES,
               "page-pool shard footprint must remain bounded");
_Static_assert(_Alignof(nalloc_page_pool_shard) == NALLOC_CACHE_LINE_BYTES,
               "page-pool shard must be cache-line aligned");
_Static_assert(sizeof(nalloc_page_pool_lock_word) == sizeof(uint32_t),
               "page-pool shard lock word must remain compact");
#endif

/* Layout and its reservations must outlive the shard. Shards start on a
 * 256-chunk boundary and never share a mutable directory or lock line. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_pool_shard_initialize(
    nalloc_page_pool_shard *shard, const nalloc_geometry_layout *layout,
    nalloc_chunk_id first_chunk, uint16_t chunk_count);

/* The following operations require a successfully initialized shard. Payload
 * commitment and descriptor publication remain caller-owned phases. */
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_page_pool_shard_allocate_range(nalloc_page_pool_shard *shard,
                                      const nalloc_vm_backend *backend,
                                      const nalloc_geometry_layout *layout,
                                      uint16_t page_count,
                                      nalloc_page_id *first_page);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_pool_shard_try_release_range(
    nalloc_page_pool_shard *shard, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_pool_shard_snapshot_read(nalloc_page_pool_shard *shard,
                                     const nalloc_geometry_layout *layout,
                                     nalloc_page_pool_shard_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_pool_shard_is_canonical(nalloc_page_pool_shard *shard,
                                    const nalloc_geometry_layout *layout);
bool nalloc_page_pool_shard_atomics_are_lock_free(
    const nalloc_page_pool_shard *shard);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
