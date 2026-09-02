#ifndef NALLOC_INTERNAL_EXTENT_DESCRIPTOR_H
#define NALLOC_INTERNAL_EXTENT_DESCRIPTOR_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/extent_class.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_transaction.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX UINT32_C(262144)
#define NALLOC_EXTENT_DESCRIPTOR_CHUNK_COUNT_MAX UINT16_C(512)

#if defined(__cplusplus)
static_assert(NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX *
                  NALLOC_EXTENT_PAGE_BYTES ==
              NALLOC_EXTENT_MAX_BYTES);
static_assert(NALLOC_EXTENT_DESCRIPTOR_CHUNK_COUNT_MAX * NALLOC_CHUNK_PAGES ==
              NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX);
#else
_Static_assert(
    NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX *NALLOC_EXTENT_PAGE_BYTES ==
        NALLOC_EXTENT_MAX_BYTES,
    "extent descriptor ceiling covers one GiB");
_Static_assert(NALLOC_EXTENT_DESCRIPTOR_CHUNK_COUNT_MAX *NALLOC_CHUNK_PAGES ==
                   NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX,
               "extent descriptor ceiling covers 512 chunks");
#endif

/* Extent descriptor ranges begin on a chunk boundary in the fixed extent tail,
 * stay within the geometry, and contain at most one GiB of 4-KiB pages. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_descriptor_range_is_valid(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, nalloc_page_descriptor descriptor);

/* Prepares every descriptor metadata page before any ordinary descriptor
 * access. Each child transaction skips rather than waits on another owner. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_extent_descriptor_prepare(const nalloc_geometry_layout *layout,
                                 const nalloc_vm_backend *backend,
                                 nalloc_owner_token claimant,
                                 nalloc_page_id anchor, uint32_t page_count);

/* Resolve first acquire-proves the exact descriptor page accessible. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_descriptor_resolve_live(const nalloc_geometry_layout *layout,
                                      nalloc_page_id page,
                                      nalloc_page_descriptor *descriptor);

/* Prepare must have returned READY for the entire range, and the caller owns
 * the claimed extent/head transition. Full validation precedes mutation. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_descriptor_try_free_state(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, nalloc_descriptor_span_free_state *state);
/* Validates the physical-prefix invariant used by a extent head: pages below
 * min(retained_pages, page_count) are RETAINED and the remainder is UNUSED. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_descriptor_try_free_prefix(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, uint32_t retained_pages);
/* The same exact pool/head claimant must first establish free_prefix. Because
 * no other writer can then change the range, these completion phases perform
 * one bounded publication pass rather than repeat the full validation scan. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_descriptor_finish_decommit(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, uint32_t retained_pages);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_descriptor_abort_decommit(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, uint32_t retained_pages);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_descriptor_try_mark_retained(const nalloc_geometry_layout *layout,
                                           nalloc_page_id anchor,
                                           uint32_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_descriptor_try_publish(const nalloc_geometry_layout *layout,
                                     nalloc_page_id anchor, uint32_t page_count,
                                     nalloc_page_descriptor descriptor);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_descriptor_try_retire(const nalloc_geometry_layout *layout,
                                    nalloc_page_id anchor, uint32_t page_count,
                                    nalloc_page_descriptor expected);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_descriptor_try_quarantine(const nalloc_geometry_layout *layout,
                                        nalloc_page_id anchor,
                                        uint32_t page_count);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
