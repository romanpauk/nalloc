#ifndef NALLOC_INTERNAL_PAGE_BITMAP_H
#define NALLOC_INTERNAL_PAGE_BITMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_CHUNK_PAGE_BITMAP_WORDS UINT8_C(8)
#define NALLOC_CHUNK_PAGE_BITMAP_BYTES ((size_t)UINT32_C(128))

/*
 * One bit per payload page; one means available. Leaves and summaries occupy
 * separate cache lines so leaf scans and owner-local summary mutations remain
 * distinct cold page-mechanism work.
 */
typedef struct {
  NALLOC_ALIGNAS(64) uint64_t free_words[NALLOC_CHUNK_PAGE_BITMAP_WORDS];
  uint8_t free_prefix_by_word[NALLOC_CHUNK_PAGE_BITMAP_WORDS];
  uint8_t free_suffix_by_word[NALLOC_CHUNK_PAGE_BITMAP_WORDS];
  uint8_t free_longest_by_word[NALLOC_CHUNK_PAGE_BITMAP_WORDS];
  uint8_t nonempty_word_mask;
  uint8_t word_count;
  uint16_t valid_page_count;
  uint16_t free_prefix;
  uint16_t free_suffix;
  uint16_t free_longest;
  uint8_t huge_page_advised;
  uint8_t padding[29];
} nalloc_chunk_page_bitmap;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_chunk_page_bitmap) ==
              NALLOC_CHUNK_PAGE_BITMAP_BYTES);
static_assert(alignof(nalloc_chunk_page_bitmap) == NALLOC_CACHE_LINE_BYTES);
#else
_Static_assert(sizeof(nalloc_chunk_page_bitmap) ==
                   NALLOC_CHUNK_PAGE_BITMAP_BYTES,
               "chunk page bitmap size is part of address geometry");
_Static_assert(_Alignof(nalloc_chunk_page_bitmap) == NALLOC_CACHE_LINE_BYTES,
               "chunk page bitmap must be cache-line aligned");
#endif

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_page_bitmap_initialize(nalloc_chunk_page_bitmap *bitmap,
                                    uint16_t valid_page_count,
                                    bool initially_available);

/* Fast mutating operations require canonical state and exclusive pool
 * ownership. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_page_bitmap_allocate(nalloc_chunk_page_bitmap *bitmap,
                                  nalloc_chunk_page_id *page);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_page_bitmap_allocate_run(nalloc_chunk_page_bitmap *bitmap,
                                      uint16_t page_count,
                                      nalloc_chunk_page_id *first_page);
/* Owner-only exact-range claim. Unlike first-fit allocation this never searches
 * and leaves the bitmap unchanged unless every requested bit is available. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_page_bitmap_claim_run_checked(nalloc_chunk_page_bitmap *bitmap,
                                           nalloc_chunk_page_id first_page,
                                           uint16_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_page_bitmap_release_run_checked(nalloc_chunk_page_bitmap *bitmap,
                                             nalloc_chunk_page_id first_page,
                                             uint16_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_chunk_page_bitmap_run_is_allocated(
    const nalloc_chunk_page_bitmap *bitmap, nalloc_chunk_page_id first_page,
    uint16_t page_count);

static inline bool
nalloc_chunk_page_bitmap_can_allocate(const nalloc_chunk_page_bitmap *bitmap,
                                      uint16_t page_count) {
  return bitmap != NULL && page_count != 0U &&
         bitmap->free_longest >= page_count;
}

/* Requires a canonical bitmap and page < valid_page_count. */
static inline bool nalloc_chunk_page_bitmap_page_is_available_unchecked(
    const nalloc_chunk_page_bitmap *bitmap, uint16_t page) {
  return (bitmap->free_words[page / UINT16_C(64)] &
          (UINT64_C(1) << (page % UINT16_C(64)))) != 0U;
}

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_page_bitmap_is_canonical(const nalloc_chunk_page_bitmap *bitmap);
NALLOC_NOINLINE NALLOC_COLD uint16_t
nalloc_chunk_page_bitmap_available(const nalloc_chunk_page_bitmap *bitmap);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
