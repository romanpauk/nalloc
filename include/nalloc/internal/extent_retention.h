#ifndef NALLOC_INTERNAL_EXTENT_RETENTION_H
#define NALLOC_INTERNAL_EXTENT_RETENTION_H

#include "nalloc/internal/page_slot.h"
#include "nalloc/internal/retention_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_EXTENT_RETENTION_PAGE_CAPACITY UINT32_C(536870912)
#define NALLOC_EXTENT_RETENTION_POLICY_BYTES ((size_t)UINT8_C(8))
#define NALLOC_EXTENT_RETENTION_CURSOR_BYTES ((size_t)UINT8_C(4))
#define NALLOC_EXTENT_RETENTION_REPORT_BYTES ((size_t)UINT8_C(16))
#define NALLOC_EXTENT_RETENTION_OBSERVATION_BYTES ((size_t)UINT8_C(8))

/* Read-only limits for one explicitly invoked shared-extent pass. */
typedef struct {
  uint32_t page_goal;
  uint16_t scan_limit;
  uint8_t reclaim_limit;
  uint8_t reserved;
} nalloc_extent_retention_policy;

/* Caller-owned descending pool position. global_group indexes the flattened
 * immutable group directory; extent indexes that group's authoritative bit. */
typedef struct {
  uint16_t global_group;
  uint16_t extent;
} nalloc_extent_retention_cursor;

typedef struct {
  uint32_t scanned_extents;
  uint32_t reclaimed_pages;
  uint16_t reclaim_calls;
  uint16_t reclaimed_extents;
  nalloc_retention_outcome outcome;
  nalloc_vm_status operation_status;
  uint16_t reserved;
} nalloc_extent_retention_report;

/* Caller-owned cold observation. retained_pages counts empty-extent physical
 * prefixes; protected_pages is the subset in transitions or quarantine. */
typedef struct {
  uint32_t retained_pages;
  uint32_t protected_pages;
} nalloc_extent_retention_observation;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_extent_retention_policy) ==
              NALLOC_EXTENT_RETENTION_POLICY_BYTES);
static_assert(sizeof(nalloc_extent_retention_cursor) ==
              NALLOC_EXTENT_RETENTION_CURSOR_BYTES);
static_assert(sizeof(nalloc_extent_retention_report) ==
              NALLOC_EXTENT_RETENTION_REPORT_BYTES);
static_assert(sizeof(nalloc_extent_retention_observation) ==
              NALLOC_EXTENT_RETENTION_OBSERVATION_BYTES);
#else
_Static_assert(sizeof(nalloc_extent_retention_policy) ==
                   NALLOC_EXTENT_RETENTION_POLICY_BYTES,
               "extent-retention policy remains eight bytes");
_Static_assert(sizeof(nalloc_extent_retention_cursor) ==
                   NALLOC_EXTENT_RETENTION_CURSOR_BYTES,
               "extent-retention cursor remains two compact indices");
_Static_assert(sizeof(nalloc_extent_retention_report) ==
                   NALLOC_EXTENT_RETENTION_REPORT_BYTES,
               "extent-retention report remains caller-owned cold output");
_Static_assert(sizeof(nalloc_extent_retention_observation) ==
                   NALLOC_EXTENT_RETENTION_OBSERVATION_BYTES,
               "extent-retention observation remains two page counts");
#endif

NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_retention_policy_is_canonical(
    const nalloc_extent_retention_policy *policy);

/* Initializes descending scan order at the largest generated extent_class.
 * Output is unchanged on failure. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_retention_cursor_initialize(
    const nalloc_page_slot_runtime *runtime,
    nalloc_extent_retention_cursor *cursor);

/* Validates one caller-owned scan position without mutation or metadata-page
 * preparation. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_retention_cursor_is_canonical(
    const nalloc_page_slot_runtime *runtime,
    const nalloc_extent_retention_cursor *cursor);

/* One bounded acquire scan of every generated group and the extent heads in
 * groups ever searched by allocation. It reads only external metadata and
 * leaves output unchanged on structural failure. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_retention_observe(
    const nalloc_page_slot_runtime *runtime,
    nalloc_extent_retention_observation *observation);

/* Scans shared availability/head metadata and invokes the existing exact
 * transaction only for AVAILABLE retained extents. The caller alone owns the
 * cursor. Races are skipped; no operation waits for another thread. */
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_retention_report
nalloc_extent_retention_reclaim(const nalloc_page_slot_runtime *runtime,
                                const nalloc_extent_retention_policy *policy,
                                nalloc_extent_retention_cursor *cursor);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
