#ifndef NALLOC_INTERNAL_PROCESS_RUNTIME_H
#define NALLOC_INTERNAL_PROCESS_RUNTIME_H

#include "nalloc/internal/allocation_runtime.h"
#include "nalloc/internal/node_reclamation.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_PROCESS_RUNTIME_BYTES ((size_t)UINT16_C(960))
#define NALLOC_PROCESS_CLAIM_ATTEMPT_BUDGET UINT32_C(2)

typedef uint8_t nalloc_process_outcome;

#define NALLOC_PROCESS_BOOTSTRAP_PUBLISHED UINT8_C(0)
#define NALLOC_PROCESS_BOOTSTRAP_FAILED UINT8_C(1)
#define NALLOC_PROCESS_BOOTSTRAP_CLEANUP_REQUIRED UINT8_C(2)
#define NALLOC_PROCESS_BOOTSTRAP_INVALID UINT8_C(3)

typedef struct {
  nalloc_process_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_process_result;

/* Caller-owned, nonmovable composition root. Bootstrap and release require
 * exclusive access. Once release-published by a coordinator, every pointer in
 * the four immutable contexts refers back into this exact object. Mutable node
 * and extent-pool metadata remains in separately guarded mappings. */
typedef struct {
  NALLOC_ALIGNAS(64) nalloc_node_pool node_pool;
  nalloc_extent_pool extent_pool;
  nalloc_geometry_layout layout;
  nalloc_small_slab_density_policy density[NALLOC_SIZE_CLASS_COUNT];
  nalloc_small_runtime small;
  nalloc_page_slot_runtime page_slots;
  nalloc_allocation_runtime allocation;
  const nalloc_vm_backend *backend;
} nalloc_process_runtime;

#if UINTPTR_MAX == UINT64_MAX && SIZE_MAX == UINT64_MAX
#if defined(__cplusplus)
static_assert(sizeof(nalloc_process_result) == 2U);
static_assert(sizeof(nalloc_process_runtime) == NALLOC_PROCESS_RUNTIME_BYTES);
static_assert(alignof(nalloc_process_runtime) == NALLOC_CACHE_LINE_BYTES);
#else
_Static_assert(sizeof(nalloc_process_result) == 2U,
               "process results remain compact");
_Static_assert(sizeof(nalloc_process_runtime) == NALLOC_PROCESS_RUNTIME_BYTES,
               "64-bit process composition remains exactly 960 bytes");
_Static_assert(_Alignof(nalloc_process_runtime) == NALLOC_CACHE_LINE_BYTES,
               "process composition begins on a cache-line boundary");
#endif
#endif

/* Initializes fresh zeroed caller storage without calling a public allocator.
 * The selected profile may fall back according to geometry-bootstrap policy.
 * Failure releases every resource acquired by this transaction unless an OS
 * release itself fails, in which case the exact cleanup handles are retained.
 */
NALLOC_NOINLINE NALLOC_COLD nalloc_process_result
nalloc_process_runtime_bootstrap(const nalloc_vm_backend *backend,
                                 nalloc_geometry_profile preferred_profile,
                                 nalloc_process_runtime *runtime);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_process_runtime_is_published(const nalloc_process_runtime *runtime);

/* Checked cold composition over the one node currently published by process
 * bootstrap. Scratch arrays cover that node's immutable registry range and
 * remain caller-owned. The shared cursor persists across calls so bounded
 * passes cannot repeatedly favor the same generated extents. Output is
 * unchanged when process composition or scratch is invalid. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_process_reclamation_step(const nalloc_process_runtime *runtime,
                                const nalloc_node_reclamation_policy *policy,
                                nalloc_owner_retention *owner_observations,
                                nalloc_retention_policy *owner_policies,
                                nalloc_extent_retention_cursor *shared_cursor,
                                nalloc_node_reclamation_report *report);

/* Requires quiescence of every registered thread. All independent resources
 * are offered for release even if one release fails. Successful completion
 * restores the exact all-zero reusable representation. */
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_process_runtime_release(nalloc_process_runtime *runtime);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
