#ifndef NALLOC_INTERNAL_METADATA_PLANE_H
#define NALLOC_INTERNAL_METADATA_PLANE_H

#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_transaction.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Ensures the commit-state page through its always-accessible root record,
 * then ensures the selected lifecycle or chunk-record page. A skipped state
 * page prevents access to its target record and is returned immediately. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_metadata_page_ensure(const nalloc_geometry_layout *layout,
                            nalloc_geometry_region_kind target_region,
                            uintptr_t target_address, nalloc_owner_token owner,
                            const nalloc_vm_backend *backend,
                            nalloc_metadata_initializer_fn initializer,
                            void *initializer_context);

/* Non-mutating recovery preflight. It reads the always-accessible root first
 * and never dereferences a state or target page unless its parent publication
 * proves that page accessible. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_metadata_page_is_ready(const nalloc_geometry_layout *layout,
                              nalloc_geometry_region_kind target_region,
                              uintptr_t target_address);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
