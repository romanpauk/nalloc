#ifndef NALLOC_INTERNAL_OWNER_RECOVERY_H
#define NALLOC_INTERNAL_OWNER_RECOVERY_H

#include <stdint.h>

#include "nalloc/internal/abandoned_set.h"
#include "nalloc/internal/owned_chunk_manifest.h"
#include "nalloc/internal/returned_run.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_owner_recovery_result;

#define NALLOC_OWNER_RECOVERY_OK UINT8_C(0)
#define NALLOC_OWNER_RECOVERY_NONE UINT8_C(1)
#define NALLOC_OWNER_RECOVERY_INVALID UINT8_C(2)
#define NALLOC_OWNER_RECOVERY_STATE_MISMATCH UINT8_C(3)
#define NALLOC_OWNER_RECOVERY_UNSIGNALED UINT8_C(4)
#define NALLOC_OWNER_RECOVERY_REJECTED UINT8_C(5)
#define NALLOC_OWNER_RECOVERY_STRANDED UINT8_C(6)
#define NALLOC_OWNER_RECOVERY_QUARANTINED UINT8_C(7)

/* The owner is already quiescent. This transaction validates its external
 * arena, writes the immutable slot manifest, release-publishes ABANDONED, then
 * signals the advisory set. UNSIGNALED is recoverable by its direct scan. */
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_recovery_result
nalloc_owner_recovery_abandon(nalloc_abandoned_set *set,
                              nalloc_owned_chunk_manifest *manifests,
                              nalloc_owner_registry_record *records,
                              uint16_t record_count,
                              const nalloc_page_arena *arena,
                              const nalloc_geometry_layout *layout,
                              nalloc_owner_token token);

/* Selects one abandoned domain, restores its private arena under the same
 * stable token, proves every referenced metadata page committed, validates the
 * exact external arena state, acquire-detaches and reconciles one returned-run
 * chain, then release-publishes ACTIVE. Detached-chain corruption terminally
 * quarantines the exact domain. Outputs remain unchanged unless recovery
 * completes. */
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_recovery_result
nalloc_owner_recovery_try_adopt(nalloc_abandoned_set *set,
                                nalloc_owned_chunk_manifest *manifests,
                                nalloc_owner_registry_record *records,
                                uint16_t record_count,
                                nalloc_returned_run_source returned_runs,
                                const nalloc_geometry_layout *layout,
                                uint8_t start_group, uint8_t group_budget,
                                nalloc_page_arena *arena,
                                nalloc_owner_token *adopted_token);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
