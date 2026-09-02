#ifndef NALLOC_INTERNAL_NODE_RETENTION_H
#define NALLOC_INTERNAL_NODE_RETENTION_H

#include "nalloc/internal/extent_retention.h"
#include "nalloc/internal/owner_registry.h"
#include "nalloc/internal/retention_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_OWNER_RETENTION_BYTES ((size_t)UINT8_C(8))
#define NALLOC_SHARED_RETENTION_BYTES ((size_t)UINT8_C(12))
#define NALLOC_NODE_OWNER_RETENTION_PAGE_CAPACITY                              \
  ((uint64_t)NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX *                            \
   (uint64_t)NALLOC_RETENTION_OWNER_PAGE_CAPACITY)
#define NALLOC_NODE_RETENTION_PAGE_CAPACITY                                    \
  (NALLOC_NODE_OWNER_RETENTION_PAGE_CAPACITY +                                 \
   (uint64_t)NALLOC_EXTENT_RETENTION_PAGE_CAPACITY)

/* Caller-owned cold observation. Array position is the stable registry slot;
 * no owner pointer or token is duplicated here. */
typedef struct {
  uint16_t retained_pages;
  uint16_t protected_pages;
  uint8_t eligible;
  uint8_t reserved[3];
} nalloc_owner_retention;

/* Caller-owned observation of the shared medium/extent pool. It is separate
 * from registry-slot records because its complete G16 page count exceeds the
 * 16-bit per-owner ceiling. */
typedef struct {
  uint32_t retained_pages;
  uint32_t protected_pages;
  uint8_t eligible;
  uint8_t reserved[3];
} nalloc_shared_retention;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_owner_retention) == NALLOC_OWNER_RETENTION_BYTES);
static_assert(sizeof(nalloc_shared_retention) == NALLOC_SHARED_RETENTION_BYTES);
static_assert(NALLOC_NODE_OWNER_RETENTION_PAGE_CAPACITY == UINT64_C(16773120));
static_assert(NALLOC_NODE_RETENTION_PAGE_CAPACITY == UINT64_C(553644032));
#else
_Static_assert(sizeof(nalloc_owner_retention) == NALLOC_OWNER_RETENTION_BYTES,
               "owner retention observations remain eight bytes");
_Static_assert(sizeof(nalloc_shared_retention) == NALLOC_SHARED_RETENTION_BYTES,
               "shared retention observation remains twelve bytes");
_Static_assert(NALLOC_NODE_OWNER_RETENTION_PAGE_CAPACITY == UINT64_C(16773120),
               "owner capacity follows registry and arena ceilings");
_Static_assert(NALLOC_NODE_RETENTION_PAGE_CAPACITY == UINT64_C(553644032),
               "node capacity includes the complete G16 shared tail");
#endif

/* Fills one existing owner policy per owner observation and one page limit for
 * the shared pool. policy supplies the exact owner pass bounds and must have a
 * zero retained-page limit; the planner replaces that field. Ineligible
 * participants receive their observed retained count and therefore cannot be
 * selected, but still consume the node limit. budget_shortfall_pages reports
 * max(0, ineligible + protected - node limit). Invalid input leaves every
 * output unchanged. The caller subtracts the shared limit from its observed
 * shared count to form a extent-retention reclaim goal. Inputs and outputs are
 * distinct caller storage. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_node_retention_plan(
    const nalloc_owner_retention *owners, uint16_t owner_count,
    const nalloc_shared_retention *shared, uint64_t retained_page_limit,
    const nalloc_retention_policy *policy,
    nalloc_retention_policy *owner_policies,
    uint32_t *shared_retained_page_limit, uint64_t *budget_shortfall_pages);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
