#ifndef NALLOC_INTERNAL_REGISTRY_PLANE_H
#define NALLOC_INTERNAL_REGISTRY_PLANE_H

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_transaction.h"
#include "nalloc/internal/owner_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
static_assert(NALLOC_OWNER_REGISTRY_RECORD_BYTES ==
              NALLOC_GEOMETRY_REGISTRY_RECORD_BYTES);
static_assert(NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT ==
              NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX);
#else
_Static_assert(NALLOC_OWNER_REGISTRY_RECORD_BYTES ==
                   NALLOC_GEOMETRY_REGISTRY_RECORD_BYTES,
               "registry plane stride matches the owner-registry record");
_Static_assert(NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT ==
                   NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX,
               "registry plane covers every owner-registry slot");
#endif

/* Lazily commits and initializes the external metadata page containing one
 * exact owner-registry slot. Output remains unchanged unless READY. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_registry_plane_prepare(const nalloc_geometry_layout *layout,
                              uint16_t slot, nalloc_owner_token owner,
                              const nalloc_vm_backend *backend,
                              nalloc_owner_registry_record **record);

/* Non-mutating arithmetic resolvers. Parent publication is acquire-observed
 * before the target registry page is accessed. Token resolution routes by
 * slot; registry operations remain responsible for generation validation. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_registry_plane_resolve(const nalloc_geometry_layout *layout,
                              uint16_t slot,
                              nalloc_owner_registry_record **record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_registry_plane_resolve_token(const nalloc_geometry_layout *layout,
                                    nalloc_owner_token token,
                                    nalloc_owner_registry_record **record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
