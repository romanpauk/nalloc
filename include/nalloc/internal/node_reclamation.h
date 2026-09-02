#ifndef NALLOC_INTERNAL_NODE_RECLAMATION_H
#define NALLOC_INTERNAL_NODE_RECLAMATION_H

#include "nalloc/internal/node_maintenance.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_NODE_RECLAMATION_POLICY_BYTES ((size_t)UINT8_C(24))
#define NALLOC_NODE_RECLAMATION_REPORT_BYTES ((size_t)UINT8_C(48))

/* Caller-selected cold bounds. The owner policy's retained-page limit is zero;
 * the node planner fills one limit per observed owner. shared_policy.page_goal
 * is the maximum shared pages reclaimed by one coordinator step. */
typedef struct {
  uint64_t retained_page_limit;
  nalloc_retention_policy owner_policy;
  nalloc_extent_retention_policy shared_policy;
} nalloc_node_reclamation_policy;

/* One completed stateless transition. request_kind and generation identify the
 * request left published by the call. observed_retained_pages is populated
 * only when consuming a fresh REPORT. The embedded shared report is NO_WORK
 * when no shared pass was selected. */
typedef struct {
  uint64_t observed_retained_pages;
  uint64_t budget_shortfall_pages;
  nalloc_extent_retention_report shared_reclamation;
  uint32_t generation;
  uint32_t shared_retained_pages;
  uint32_t shared_retained_page_limit;
  nalloc_node_maintenance_request_kind request_kind;
  uint8_t reserved[3];
} nalloc_node_reclamation_report;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_node_reclamation_policy) ==
              NALLOC_NODE_RECLAMATION_POLICY_BYTES);
static_assert(sizeof(nalloc_node_reclamation_report) ==
              NALLOC_NODE_RECLAMATION_REPORT_BYTES);
#else
_Static_assert(sizeof(nalloc_node_reclamation_policy) ==
                   NALLOC_NODE_RECLAMATION_POLICY_BYTES,
               "node reclamation policy remains three compact values");
_Static_assert(sizeof(nalloc_node_reclamation_report) ==
                   NALLOC_NODE_RECLAMATION_REPORT_BYTES,
               "node reclamation report remains caller-owned cold output");
#endif

/* Advances exactly one request-kind transition. owners points at first_slot.
 * The two owner arrays and shared cursor are caller-owned and persistent only
 * across explicit coordinator calls. Normal allocation/free paths do not call
 * this function. It never waits or retries an owner or extent and invokes at
 * most one bounded shared reclaim pass. Output is unchanged unless the
 * transport transition completes; GENERATION_EXHAUSTED may complete an
 * existing REPORT/RECLAIM request and publish that terminal NONE state. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_reclamation_step(nalloc_node_maintenance *maintenance,
                             nalloc_owner_registry_record *owners,
                             uint16_t first_slot, uint16_t owner_count,
                             const nalloc_page_slot_runtime *page_slots,
                             const nalloc_node_reclamation_policy *policy,
                             nalloc_owner_retention *owner_observations,
                             nalloc_retention_policy *owner_policies,
                             nalloc_extent_retention_cursor *shared_cursor,
                             nalloc_node_reclamation_report *report);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
