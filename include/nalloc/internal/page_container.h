#ifndef NALLOC_INTERNAL_PAGE_CONTAINER_H
#define NALLOC_INTERNAL_PAGE_CONTAINER_H

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_transaction.h"
#include "nalloc/internal/page_bitmap.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_PAGE_CONTAINER_CHUNKS UINT8_C(8)
#define NALLOC_PAGE_CONTAINER_PAGES                                            \
  ((uint32_t)NALLOC_PAGE_CONTAINER_CHUNKS * (uint32_t)NALLOC_CHUNK_PAGES)

typedef struct {
  nalloc_page_id first;
  uint32_t page_count;
} nalloc_page_range;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_page_range) == 8U);
#else
_Static_assert(sizeof(nalloc_page_range) == 8U,
               "page ranges are two compact words");
#endif

/* Prepare the already-reserved chunk-record plane for one owner-private
 * container. Publication of the owning container remains the caller's
 * transaction. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_page_container_prepare(const nalloc_geometry_layout *layout,
                              const nalloc_vm_backend *backend,
                              nalloc_owner_token owner, nalloc_page_id first,
                              uint32_t page_count);

/* Exact owner-only logical range operations. One means available in the
 * existing per-chunk bitmaps. Reservation searches low or high but performs
 * no descriptor, payload, VM, or shared-state operation. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_container_reserve(const nalloc_geometry_layout *layout,
                              nalloc_page_id first, uint32_t container_pages,
                              uint32_t page_count, uint32_t alignment_pages,
                              bool high, nalloc_page_range *range);
/* Reserve the maximal prefix of the highest available run whose high-end
 * minimum_pages allocation is aligned. This creates one long descending
 * owner cursor epoch without committing or touching payload pages. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_container_reserve_tail(
    const nalloc_geometry_layout *layout, nalloc_page_id first,
    uint32_t container_pages, uint32_t minimum_pages, uint32_t alignment_pages,
    nalloc_page_range *range);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_container_return(const nalloc_geometry_layout *layout,
                             nalloc_page_id first, uint32_t container_pages,
                             nalloc_page_range range);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_container_is_empty(const nalloc_geometry_layout *layout,
                               nalloc_page_id first, uint32_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_container_is_canonical(const nalloc_geometry_layout *layout,
                                   nalloc_page_id first, uint32_t page_count);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
