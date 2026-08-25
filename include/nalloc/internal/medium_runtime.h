#ifndef NALLOC_INTERNAL_MEDIUM_RUNTIME_H
#define NALLOC_INTERNAL_MEDIUM_RUNTIME_H

#include "nalloc/internal/owner_domain.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_MEDIUM_RUNTIME_BYTES                                            \
  (sizeof(void *) * (size_t)UINT8_C(3) + (size_t)UINT8_C(8))

typedef uint8_t nalloc_medium_outcome;

#define NALLOC_MEDIUM_OK UINT8_C(0)
#define NALLOC_MEDIUM_UNSUPPORTED_SIZE UINT8_C(1)
#define NALLOC_MEDIUM_UNAVAILABLE UINT8_C(2)
#define NALLOC_MEDIUM_RETRYABLE UINT8_C(3)
#define NALLOC_MEDIUM_QUARANTINED UINT8_C(4)
#define NALLOC_MEDIUM_FAILED UINT8_C(5)
#define NALLOC_MEDIUM_INVALID UINT8_C(6)

typedef struct {
  uint16_t reclaimed_count;
  nalloc_medium_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_medium_result;

/* Read-only after publication. Claim hints remain caller-owned policy so the
 * same owner domain can be shared with the slab regime without adding thread
 * state here. */
typedef struct {
  const nalloc_geometry_layout *layout;
  const nalloc_node_pool *pool;
  const nalloc_vm_backend *backend;
  uint32_t claim_attempt_budget;
  uint32_t reserved;
} nalloc_medium_runtime;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_medium_result) == 4U);
static_assert(sizeof(nalloc_medium_runtime) == NALLOC_MEDIUM_RUNTIME_BYTES);
#else
_Static_assert(sizeof(nalloc_medium_result) == 4U,
               "medium results include a bounded reclaimed count");
_Static_assert(sizeof(nalloc_medium_runtime) == NALLOC_MEDIUM_RUNTIME_BYTES,
               "medium runtime contains three pointers and two words");
#endif

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_medium_runtime_is_canonical(const nalloc_medium_runtime *runtime);

/* Native-page-aligned mechanism boundary. Supported requests occupy 2..512
 * pages in one chunk. Public regime thresholds and larger alignment are policy
 * layered above this function. Output remains unchanged on failure. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result
nalloc_medium_allocate(const nalloc_medium_runtime *runtime,
                       nalloc_owner_domain *owner, uint32_t start_group,
                       uint16_t start_local, size_t size, uintptr_t *address);

/* Validates an exact live medium user pointer entirely through external
 * metadata. Same-owner return retires directly; a different registered owner
 * publishes through the target registry's returned-run stack. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result
nalloc_medium_deallocate(const nalloc_medium_runtime *runtime,
                         nalloc_owner_domain *current_owner, uintptr_t address);

/* Exact live allocation-base lookup through descriptor/run-head metadata.
 * Requires lifecycle synchronization with deallocation. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_medium_usable_size(const nalloc_medium_runtime *runtime,
                          uintptr_t address, size_t *usable_size);

/* Same-owner medium-to-medium shape transaction. Equal page capacity is an OK
 * no-op. Growth claims only the adjacent suffix; lack of adjacency is
 * UNAVAILABLE with the old allocation unchanged. Shrink returns its suffix
 * after external descriptor replacement. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result nalloc_medium_resize_in_place(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner,
    uintptr_t address, size_t size);

/* The stable owner acquire-detaches and reconciles its complete current stack.
 * Empty is OK with reclaimed_count zero. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result nalloc_medium_drain_returned(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner);

/* Cold abandoned-owner composition. It first drains one current returned-run
 * snapshot, then classifies every remaining page-run descriptor in the
 * bounded owner arena. A live or in-flight remote return sets has_live; an
 * all-empty domain leaves it false. QUARANTINED requires the exact registry
 * domain to remain terminal; returned-chain failure may have already published
 * that state, otherwise the composing caller owns it. Output remains unchanged
 * on failure. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result
nalloc_medium_reconcile_abandoned(const nalloc_medium_runtime *runtime,
                                  nalloc_owner_domain *owner, bool *has_live);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
