#ifndef NALLOC_INTERNAL_MANIFEST_PLANE_H
#define NALLOC_INTERNAL_MANIFEST_PLANE_H

#include "nalloc/internal/metadata_transaction.h"
#include "nalloc/internal/owned_chunk_manifest.h"
#include "nalloc/internal/owner_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
static_assert(NALLOC_OWNED_CHUNK_MANIFEST_BYTES ==
              NALLOC_GEOMETRY_MANIFEST_RECORD_BYTES);
static_assert(NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT ==
              NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX);
#else
_Static_assert(NALLOC_OWNED_CHUNK_MANIFEST_BYTES ==
                   NALLOC_GEOMETRY_MANIFEST_RECORD_BYTES,
               "manifest plane stride matches the manifest record");
_Static_assert(NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT ==
                   NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX,
               "manifest plane covers every owner-registry slot");
#endif

/* Lazily commits and initializes the external metadata page containing one
 * exact owner-slot manifest. Output remains unchanged unless READY. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_manifest_plane_prepare(const nalloc_geometry_layout *layout,
                              uint16_t slot, nalloc_owner_token owner,
                              const nalloc_vm_backend *backend,
                              nalloc_owned_chunk_manifest **manifest);

/* Non-mutating arithmetic resolver. Parent publication is acquire-observed
 * before the target manifest page is accessed. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_manifest_plane_resolve(const nalloc_geometry_layout *layout,
                              uint16_t slot,
                              nalloc_owned_chunk_manifest **manifest);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
