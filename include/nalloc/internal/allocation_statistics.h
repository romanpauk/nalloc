#ifndef NALLOC_INTERNAL_ALLOCATION_STATISTICS_H
#define NALLOC_INTERNAL_ALLOCATION_STATISTICS_H

#include "nalloc/internal/allocation_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_ALLOCATION_OWNER_STATISTICS_BYTES ((size_t)UINT16_C(128))
#define NALLOC_ALLOCATION_LARGE_STATISTICS_BYTES ((size_t)UINT8_C(96))

/* Derived from one quiescent registered owner's ordinary chunks. Small
 * requested bytes are deliberately unavailable because payload allocations
 * carry no per-object requested-size metadata. */
typedef struct {
  uint64_t chunk_count;
  uint64_t ordinary_available_pages;
  uint64_t ordinary_retained_pages;
  uint64_t ordinary_quarantined_pages;
  uint64_t ordinary_unresolved_pages;
  uint64_t small_slab_count;
  uint64_t small_live_objects;
  uint64_t small_remote_pending_objects;
  uint64_t small_live_usable_bytes;
  uint64_t medium_live_runs;
  uint64_t medium_remote_pending_runs;
  uint64_t medium_live_requested_bytes;
  uint64_t medium_live_usable_bytes;
  uint64_t described_payload_pages;
  uint64_t committed_payload_pages;
  uint64_t reserved;
} nalloc_allocation_owner_statistics;

/* Derived from the complete fixed large backing partition under global
 * large-operation quiescence. live_extents counts exact live variable runs;
 * available/retained/quarantined/unresolved extents describe backing-container
 * lifecycle. Retained payload pages include unused container tails and returned
 * runs. Exact requested/usable bytes come from external run-start descriptors.
 * Unresolved claims have inaccessible/unpublished head metadata, so physical
 * state is not guessed. */
typedef struct {
  uint64_t group_count;
  uint64_t extent_capacity;
  uint64_t available_extents;
  uint64_t live_extents;
  uint64_t retained_extents;
  uint64_t quarantined_extents;
  uint64_t unresolved_extents;
  uint64_t live_requested_bytes;
  uint64_t live_usable_bytes;
  uint64_t described_payload_pages;
  uint64_t committed_payload_pages;
  uint64_t retained_payload_pages;
} nalloc_allocation_large_statistics;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_allocation_owner_statistics) ==
              NALLOC_ALLOCATION_OWNER_STATISTICS_BYTES);
static_assert(sizeof(nalloc_allocation_large_statistics) ==
              NALLOC_ALLOCATION_LARGE_STATISTICS_BYTES);
#else
_Static_assert(sizeof(nalloc_allocation_owner_statistics) ==
                   NALLOC_ALLOCATION_OWNER_STATISTICS_BYTES,
               "owner statistics remain caller-owned cold output");
_Static_assert(sizeof(nalloc_allocation_large_statistics) ==
                   NALLOC_ALLOCATION_LARGE_STATISTICS_BYTES,
               "large statistics remain caller-owned cold output");
#endif

/* Exact snapshots require the documented scope to be quiescent. Both calls are
 * read-only, allocation-free, bounded, and leave output unchanged on failure.
 */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_allocation_owner_statistics_snapshot_checked(
    const nalloc_allocation_runtime *runtime, const nalloc_owner_domain *owner,
    nalloc_allocation_owner_statistics *statistics);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_allocation_large_statistics_snapshot_checked(
    const nalloc_allocation_runtime *runtime,
    nalloc_allocation_large_statistics *statistics);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
