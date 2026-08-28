#ifndef NALLOC_INTERNAL_LARGE_PLANE_H
#define NALLOC_INTERNAL_LARGE_PLANE_H

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/large_head.h"
#include "nalloc/internal/metadata_transaction.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
static_assert(NALLOC_LARGE_HEAD_RECORD_BYTES ==
              NALLOC_GEOMETRY_PAGE_RANGE_RECORD_BYTES);
#else
_Static_assert(NALLOC_LARGE_HEAD_RECORD_BYTES ==
                   NALLOC_GEOMETRY_PAGE_RANGE_RECORD_BYTES,
               "large heads share the allocation-head shadow stride");
#endif

/* Lazily commits and initializes the existing three-level allocation-head
 * path for one chunk-aligned anchor in the fixed large tail. Output remains
 * unchanged unless READY. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_large_plane_prepare(const nalloc_geometry_layout *layout,
                           nalloc_page_id anchor, nalloc_owner_token claimant,
                           const nalloc_vm_backend *backend,
                           nalloc_large_head_record **record);

/* Non-mutating arithmetic lookup. Every parent readiness publication is
 * acquire-observed before the target metadata page is accessed. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_plane_resolve(const nalloc_geometry_layout *layout,
                           nalloc_page_id anchor,
                           nalloc_large_head_record **record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
