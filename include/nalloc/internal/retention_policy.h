#ifndef NALLOC_INTERNAL_RETENTION_POLICY_H
#define NALLOC_INTERNAL_RETENTION_POLICY_H

#include "nalloc/internal/page_arena.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_RETENTION_OWNER_PAGE_CAPACITY                                   \
  ((uint16_t)(NALLOC_PAGE_ARENA_CHUNK_CAPACITY * NALLOC_CHUNK_PAGES))
#define NALLOC_RETENTION_POLICY_BYTES ((size_t)UINT8_C(8))
#define NALLOC_RETENTION_RESULT_BYTES ((size_t)UINT8_C(12))

typedef struct {
  uint16_t retained_page_limit;
  uint16_t maximum_pages_per_pass;
  uint16_t minimum_run_pages;
  uint8_t maximum_runs_per_pass;
  uint8_t reserved;
} nalloc_retention_policy;

typedef uint8_t nalloc_retention_outcome;

#define NALLOC_RETENTION_OK UINT8_C(0)
#define NALLOC_RETENTION_NO_WORK UINT8_C(1)
#define NALLOC_RETENTION_PARTIAL UINT8_C(2)
#define NALLOC_RETENTION_QUARANTINED UINT8_C(3)
#define NALLOC_RETENTION_INVALID UINT8_C(4)

typedef struct {
  uint16_t retained_pages_observed;
  uint16_t attempted_pages;
  uint16_t reclaimed_pages;
  uint8_t attempted_runs;
  uint8_t reclaimed_runs;
  nalloc_retention_outcome outcome;
  nalloc_vm_status operation_status;
  uint16_t reserved;
} nalloc_retention_result;

#if defined(__cplusplus)
static_assert(NALLOC_RETENTION_OWNER_PAGE_CAPACITY == 4096U);
static_assert(sizeof(nalloc_retention_policy) == NALLOC_RETENTION_POLICY_BYTES);
static_assert(sizeof(nalloc_retention_result) == NALLOC_RETENTION_RESULT_BYTES);
#else
_Static_assert(NALLOC_RETENTION_OWNER_PAGE_CAPACITY == UINT16_C(4096),
               "retention scans remain bounded by one owner arena");
_Static_assert(sizeof(nalloc_retention_policy) == NALLOC_RETENTION_POLICY_BYTES,
               "retention policy remains a compact read-only value");
_Static_assert(sizeof(nalloc_retention_result) == NALLOC_RETENTION_RESULT_BYTES,
               "retention pass result remains caller-owned cold output");
#endif

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_retention_policy_is_canonical(const nalloc_retention_policy *policy);

/* Owner-exclusive retained-page observation shared by REPORT and exact
 * reclamation. It validates the complete arena shape, reads only external
 * metadata, and leaves output unchanged on failure. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_retention_owner_retained_pages(const nalloc_page_arena *arena,
                                      const nalloc_geometry_layout *layout,
                                      uint16_t *retained_pages);

/* Owner-exclusive, metadata-derived policy pass. Complete all-retained empty
 * chunks are selected before smaller retained runs and are never split solely
 * to meet a sub-chunk soft excess. The complete arena is validated before the
 * first VM operation. The exact page-arena transaction owns exclusion,
 * decommit publication, and quarantine. */
NALLOC_NOINLINE NALLOC_COLD nalloc_retention_result
nalloc_retention_reclaim_owner(const nalloc_retention_policy *policy,
                               nalloc_page_arena *arena,
                               const nalloc_geometry_layout *layout,
                               const nalloc_vm_backend *backend);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
