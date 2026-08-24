#ifndef NALLOC_INTERNAL_RUN_PLANE_H
#define NALLOC_INTERNAL_RUN_PLANE_H

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_transaction.h"
#include "nalloc/internal/run_head.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
static_assert(NALLOC_RUN_HEAD_RECORD_BYTES == NALLOC_GEOMETRY_RUN_RECORD_BYTES);
#else
_Static_assert(NALLOC_RUN_HEAD_RECORD_BYTES == NALLOC_GEOMETRY_RUN_RECORD_BYTES,
               "run plane stride matches the run-head record");
#endif

/* Lazily commits and initializes the three-level external metadata path for
 * one exact run-head record. Output remains unchanged unless READY. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_run_plane_prepare(const nalloc_geometry_layout *layout,
                         nalloc_page_id page, nalloc_owner_token owner,
                         const nalloc_vm_backend *backend,
                         nalloc_run_head_record **record);

/* Non-mutating arithmetic resolver for returned-run reconciliation. Each
 * parent publication is acquire-observed before the child page is accessed. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_run_plane_resolve(void *context, nalloc_page_id page,
                         nalloc_run_head_record **record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
