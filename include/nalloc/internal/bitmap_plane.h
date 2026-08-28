#ifndef NALLOC_INTERNAL_BITMAP_PLANE_H
#define NALLOC_INTERNAL_BITMAP_PLANE_H

#include "nalloc/internal/bitmap.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_transaction.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
static_assert(sizeof(nalloc_local_bitmap) ==
              NALLOC_GEOMETRY_LOCAL_RECORD_BYTES);
#else
_Static_assert(sizeof(nalloc_local_bitmap) ==
                   NALLOC_GEOMETRY_LOCAL_RECORD_BYTES,
               "slab local-plane stride matches its bitmap record");
_Static_assert(sizeof(nalloc_remote_bitmap) ==
                   NALLOC_GEOMETRY_REMOTE_RECORD_BYTES,
               "slab remote-plane stride matches its bitmap record");
#endif

typedef struct {
  nalloc_local_bitmap *local;
  nalloc_remote_bitmap *remote;
} nalloc_bitmap_plane_records;

/* Lazily prepares both independently guarded record pages. A committed local
 * page remains valid if remote preparation is skipped or fails. Output stays
 * unchanged unless both records are accessible. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_bitmap_plane_prepare(const nalloc_geometry_layout *layout,
                            nalloc_page_id anchor, nalloc_owner_token owner,
                            const nalloc_vm_backend *backend,
                            nalloc_bitmap_plane_records *records);

/* Validating cold resolver. Descriptor publication proves this readiness on the
 * normal allocation/free path, which uses direct arithmetic instead. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_bitmap_plane_resolve(const nalloc_geometry_layout *layout,
                            nalloc_page_id anchor,
                            nalloc_bitmap_plane_records *records);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
