#ifndef NALLOC_INTERNAL_NODE_MAINTENANCE_H
#define NALLOC_INTERNAL_NODE_MAINTENANCE_H

#include "nalloc/internal/node_retention.h"
#include "nalloc/internal/owner_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_NODE_MAINTENANCE_BYTES NALLOC_CACHE_LINE_BYTES
#define NALLOC_NODE_MAINTENANCE_REQUEST_BYTES ((size_t)UINT8_C(32))
#define NALLOC_NODE_MAINTENANCE_REPORT_BYTES ((size_t)UINT8_C(8))
#define NALLOC_NODE_MAINTENANCE_GENERATION_MAX UINT32_C(0x0fffffff)

typedef uint8_t nalloc_node_maintenance_request_kind;

#define NALLOC_NODE_MAINTENANCE_REQUEST_NONE UINT8_C(0)
#define NALLOC_NODE_MAINTENANCE_REQUEST_PUBLISHING UINT8_C(1)
#define NALLOC_NODE_MAINTENANCE_REQUEST_REPORT UINT8_C(2)
#define NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM UINT8_C(3)

typedef uint8_t nalloc_node_maintenance_status;

#define NALLOC_NODE_MAINTENANCE_READY UINT8_C(0)
#define NALLOC_NODE_MAINTENANCE_NO_REQUEST UINT8_C(1)
#define NALLOC_NODE_MAINTENANCE_GENERATION_EXHAUSTED UINT8_C(2)
#define NALLOC_NODE_MAINTENANCE_INVALID UINT8_C(3)

typedef struct {
  uint64_t retained_page_limit;
  nalloc_retention_policy owner_policy;
  uint32_t shared_retained_page_limit;
  uint32_t generation;
  nalloc_node_maintenance_request_kind kind;
  uint8_t reserved[7];
} nalloc_node_maintenance_request;

typedef struct {
  uint32_t generation;
  uint16_t retained_pages;
  nalloc_retention_outcome outcome;
  uint8_t reserved;
} nalloc_node_maintenance_report;

#if defined(__cplusplus)
typedef struct nalloc_node_maintenance nalloc_node_maintenance;
static_assert(sizeof(nalloc_node_maintenance_request) ==
              NALLOC_NODE_MAINTENANCE_REQUEST_BYTES);
static_assert(sizeof(nalloc_node_maintenance_report) ==
              NALLOC_NODE_MAINTENANCE_REPORT_BYTES);
#else
typedef _Atomic uint64_t nalloc_node_maintenance_atomic_word;

typedef struct nalloc_node_maintenance {
  NALLOC_ALIGNAS(64) nalloc_node_maintenance_atomic_word request;
  nalloc_node_maintenance_atomic_word owner_policy;
  nalloc_node_maintenance_atomic_word shared_retained_page_limit;
  uint8_t padding[40];
} nalloc_node_maintenance;

_Static_assert(sizeof(nalloc_node_maintenance) == NALLOC_NODE_MAINTENANCE_BYTES,
               "node maintenance request occupies one cache line");
_Static_assert(_Alignof(nalloc_node_maintenance) == NALLOC_CACHE_LINE_BYTES,
               "node maintenance request remains cache-line isolated");
_Static_assert(sizeof(nalloc_node_maintenance_request) ==
                   NALLOC_NODE_MAINTENANCE_REQUEST_BYTES,
               "owner request snapshot remains caller-owned cold output");
_Static_assert(sizeof(nalloc_node_maintenance_report) ==
                   NALLOC_NODE_MAINTENANCE_REPORT_BYTES,
               "owner report snapshot remains caller-owned cold output");

/* Allocation transitions use this advisory relaxed load only to avoid the
 * complete owner boundary when no final request is published. A false result
 * may defer level-triggered work to a later transition. A true result is
 * followed by the acquire/validation protocol below before any mutation. */
static inline bool
nalloc_node_maintenance_requested(const nalloc_node_maintenance *maintenance) {
  const uint64_t raw =
      atomic_load_explicit(&maintenance->request, memory_order_relaxed);
  const uint64_t kind = (raw >> UINT32_C(30)) & UINT64_C(3);
  return kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT ||
         kind == NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM;
}
#endif

bool nalloc_node_maintenance_initialize(nalloc_node_maintenance *maintenance);
bool nalloc_node_maintenance_atomics_are_lock_free(
    const nalloc_node_maintenance *maintenance,
    const nalloc_owner_registry_record *owner);

/* The coordinator is the only publisher. Every input is validated before the
 * first request mutation. Report requests are O(1) node-wide publications;
 * reclaim requests publish one complete policy per registry position and the
 * shared retained-page limit from the aggregate planner. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_maintenance_publish_report_request(
    nalloc_node_maintenance *maintenance, uint64_t retained_page_limit,
    uint32_t *generation);
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_maintenance_publish_reclaim_request(
    nalloc_node_maintenance *maintenance, nalloc_owner_registry_record *owners,
    uint16_t owner_count, uint64_t retained_page_limit,
    const nalloc_retention_policy *owner_policy,
    const nalloc_retention_policy *owner_policies,
    uint32_t shared_retained_page_limit, uint32_t *generation);

/* Release-clears one exact published generation. It never waits for an owner
 * that already copied the request; a late report remains generation-tagged and
 * cannot satisfy a later request. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_maintenance_complete(nalloc_node_maintenance *maintenance,
                                 uint32_t generation);

/* One coordinator-side acquire snapshot. A stable NONE request is returned as
 * READY so a stateless scheduler can select its next transition. PUBLISHING is
 * NO_REQUEST. RECLAIM reads the common owner policy and shared limit, then
 * verifies the request word once; it never retries. Output is unchanged unless
 * READY. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_maintenance_request_read(const nalloc_node_maintenance *maintenance,
                                     nalloc_node_maintenance_request *request);

/* One cold owner safe point reads a stable request without retrying. Only a
 * reclaim request reads the token-specific page limit. A report already
 * published for this generation is a no-request result. Output remains
 * unchanged unless READY. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_maintenance_owner_request_read(
    const nalloc_node_maintenance *maintenance,
    const nalloc_owner_registry_record *owner, nalloc_owner_token owner_token,
    nalloc_node_maintenance_request *request);

/* The stable owner token is the only writer of its report word. Reclamation
 * outcome reuses nalloc_retention_outcome; a report-only request uses OK. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_maintenance_owner_report_publish(
    nalloc_owner_registry_record *owner, nalloc_owner_token owner_token,
    const nalloc_node_maintenance_request *request, uint16_t retained_pages,
    nalloc_retention_outcome outcome);

/* Coordinator-side nonblocking read. Missing, late, or reused-slot reports are
 * NO_REQUEST and leave output unchanged. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_maintenance_owner_report_read(
    const nalloc_owner_registry_record *owner, nalloc_owner_token owner_token,
    uint32_t generation, nalloc_node_maintenance_report *report);

/* One coordinator pass converts a published REPORT or RECLAIM generation into
 * planner-shaped owner observations. REPORT accepts only matching OK reports.
 * RECLAIM also accepts matching NO_WORK/PARTIAL outcomes; QUARANTINED reports
 * contribute their exact remaining pages as a fully protected ineligible
 * amount. A stable abandoned owner contributes its report but is ineligible
 * until adoption. Missing, transitioning, invalid, corrupt, or concurrently
 * reused live records are conservatively charged at the complete owner-page
 * capacity and marked ineligible. Stable uninitialized/available slots
 * contribute zero. The pass never retries or waits. Output is required only
 * when owner_count is nonzero and is written only after all scalar inputs and
 * the request are validated. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_node_maintenance_collect_owner_reports(
    const nalloc_node_maintenance *maintenance,
    const nalloc_owner_registry_record *owners, uint16_t first_slot,
    uint16_t owner_count, uint32_t generation,
    nalloc_owner_retention *retention);

/* Complete inspection requires external quiescence. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_node_maintenance_is_canonical(const nalloc_node_maintenance *maintenance,
                                     const nalloc_owner_registry_record *owners,
                                     uint16_t owner_count);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
