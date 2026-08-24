#ifndef NALLOC_INTERNAL_CHUNK_DIRECTORY_H
#define NALLOC_INTERNAL_CHUNK_DIRECTORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/hierarchical_bitmap.h"
#include "nalloc/internal/id.h"
#include "nalloc/internal/page_bitmap.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_CHUNK_DIRECTORY_CAPACITY UINT16_C(256)
#define NALLOC_CHUNK_DIRECTORY_INTERNAL_NODES UINT16_C(255)
#define NALLOC_CHUNK_DIRECTORY_CATEGORY_COUNT UINT8_C(3)
#define NALLOC_CHUNK_DIRECTORY_BYTES ((size_t)UINT32_C(640))

typedef uint8_t nalloc_chunk_category;

#define NALLOC_CHUNK_CLOSED UINT8_C(0)
#define NALLOC_CHUNK_FULL UINT8_C(1)
#define NALLOC_CHUNK_PARTIAL UINT8_C(2)
#define NALLOC_CHUNK_EMPTY UINT8_C(3)

typedef struct {
  NALLOC_ALIGNAS(64) nalloc_chunk_id first_chunk;
  uint16_t chunk_count;
  uint16_t reserved;
  uint16_t partial_max_run[NALLOC_CHUNK_DIRECTORY_INTERNAL_NODES];
  uint8_t tree_padding[2];
  nalloc_hierarchical_bitmap categories[NALLOC_CHUNK_DIRECTORY_CATEGORY_COUNT];
} nalloc_chunk_directory;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_chunk_directory) == NALLOC_CHUNK_DIRECTORY_BYTES);
static_assert(alignof(nalloc_chunk_directory) == NALLOC_CACHE_LINE_BYTES);
#else
_Static_assert(sizeof(nalloc_chunk_directory) == NALLOC_CHUNK_DIRECTORY_BYTES,
               "chunk directory footprint must remain bounded");
_Static_assert(_Alignof(nalloc_chunk_directory) == NALLOC_CACHE_LINE_BYTES,
               "chunk directory shard must be cache-line aligned");
#endif

/* The enclosing node-pool shard provides exclusive mutation ownership. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_directory_initialize(nalloc_chunk_directory *directory,
                                  nalloc_chunk_id first_chunk,
                                  uint16_t chunk_count);

/* Records is the arithmetic chunk-record base for this directory shard. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_directory_update(nalloc_chunk_directory *directory,
                              const nalloc_chunk_page_bitmap *records,
                              nalloc_chunk_id chunk);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_directory_close_empty(nalloc_chunk_directory *directory,
                                   nalloc_chunk_id chunk);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_directory_find_closed(const nalloc_chunk_directory *directory,
                                   nalloc_chunk_id *chunk);

/* Exact first fit: partial chunks precede empty chunks. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_directory_find(const nalloc_chunk_directory *directory,
                            const nalloc_chunk_page_bitmap *records,
                            uint16_t page_count, nalloc_chunk_id *chunk);

nalloc_chunk_category
nalloc_chunk_directory_category(const nalloc_chunk_directory *directory,
                                nalloc_chunk_id chunk);
const char *nalloc_chunk_category_name(nalloc_chunk_category category);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_directory_is_canonical(const nalloc_chunk_directory *directory,
                                    const nalloc_chunk_page_bitmap *records);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
