#ifndef NALLOC_INTERNAL_ALLOCATION_RUNTIME_H
#define NALLOC_INTERNAL_ALLOCATION_RUNTIME_H

#include "nalloc/internal/allocation_policy.h"
#include "nalloc/internal/large_runtime.h"
#include "nalloc/internal/retention_policy.h"
#include "nalloc/internal/small_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_ALLOCATION_RUNTIME_BYTES (sizeof(void *) * (size_t)UINT8_C(3))

typedef uint8_t nalloc_allocation_outcome;

#define NALLOC_DISPATCH_OK UINT8_C(0)
#define NALLOC_DISPATCH_UNSUPPORTED UINT8_C(1)
#define NALLOC_DISPATCH_UNAVAILABLE UINT8_C(2)
#define NALLOC_DISPATCH_RETRYABLE UINT8_C(3)
#define NALLOC_DISPATCH_QUARANTINED UINT8_C(4)
#define NALLOC_DISPATCH_FAILED UINT8_C(5)
#define NALLOC_DISPATCH_INVALID UINT8_C(6)

typedef struct {
  nalloc_allocation_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_allocation_result;

/* Immutable composition root. The three mechanism contexts share one geometry
 * and backend; small and medium also share one ordinary-chunk pool. */
typedef struct {
  const nalloc_small_runtime *small;
  const nalloc_large_runtime *large;
  const nalloc_allocation_policy_record *policy;
} nalloc_allocation_runtime;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_allocation_result) == 2U);
static_assert(sizeof(nalloc_allocation_runtime) ==
              NALLOC_ALLOCATION_RUNTIME_BYTES);
#else
_Static_assert(sizeof(nalloc_allocation_result) == 2U,
               "allocation results remain compact");
_Static_assert(sizeof(nalloc_allocation_runtime) ==
                   NALLOC_ALLOCATION_RUNTIME_BYTES,
               "allocation runtime contains only three immutable pointers");
#endif

NALLOC_NOINLINE NALLOC_COLD bool nalloc_allocation_runtime_is_canonical(
    const nalloc_allocation_runtime *runtime);

/* Explicit owner-thread maintenance boundary. The caller has made the
 * registered thread quiescent and owns policy selection/scheduling. This does
 * not drain remote returns, retire slabs, or reclaim shared large extents. It
 * validates the complete runtime/thread before applying the bounded ordinary-
 * page retention policy to the thread's stable owner arena. */
NALLOC_NOINLINE NALLOC_COLD nalloc_retention_result
nalloc_allocation_try_reclaim_owner(const nalloc_allocation_runtime *runtime,
                                    nalloc_thread *thread,
                                    const nalloc_retention_policy *policy);

/* Trusted registered-owner epoch. One cold safe point consumes at most one
 * published node request, then publishes the retained pages remaining after
 * that work. The request reader and retention mechanism validate shared and
 * arena metadata before mutation; already established runtime/thread geometry
 * is not revalidated. Output is optional and is written only after report
 * publication succeeds. No-request is a normal nonmutating outcome. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_maintenance_status
nalloc_allocation_owner_maintenance(const nalloc_allocation_runtime *runtime,
                                    nalloc_thread *thread,
                                    nalloc_retention_result *retention);

NALLOC_NOINLINE nalloc_allocation_result nalloc_allocation_allocate_slow(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    nalloc_allocation_route route, size_t size, size_t alignment,
    uintptr_t *address);

/* The caller supplied a canonical route classified once against
 * runtime->policy. This is the active route consumer shared by dynamic C
 * dispatch and fixed-class C++ integration. */
static inline nalloc_allocation_result
nalloc_allocation_allocate_route(const nalloc_allocation_runtime *runtime,
                                 nalloc_thread *thread,
                                 nalloc_allocation_route route, size_t size,
                                 size_t alignment, uintptr_t *address) {
  if (route.regime == NALLOC_ALLOCATION_SMALL &&
      nalloc_small_allocate_class(thread, runtime->small->layout,
                                  route.size_class, address)) {
    const nalloc_allocation_result result = {NALLOC_DISPATCH_OK, NALLOC_VM_OK};
    return result;
  }
  if (route.regime != NALLOC_ALLOCATION_SMALL &&
      nalloc_large_allocate_active(runtime->large, &thread->large_active,
                                   route.page_count, size, alignment,
                                   address)) {
    const nalloc_allocation_result result = {NALLOC_DISPATCH_OK, NALLOC_VM_OK};
    return result;
  }
  return nalloc_allocation_allocate_slow(runtime, thread, route, size,
                                         alignment, address);
}

/* Trusted registered-thread boundary. Size is nonzero, alignment is a
 * power-of-two, and output is nonnull. The small-slabs hit is completely
 * inline and has no atomic operation. */
static inline nalloc_allocation_result
nalloc_allocation_allocate(const nalloc_allocation_runtime *runtime,
                           nalloc_thread *thread, size_t size, size_t alignment,
                           uintptr_t *address) {
  const nalloc_allocation_route route =
      nalloc_allocation_policy_route(runtime->policy, size, alignment);
  return nalloc_allocation_allocate_route(runtime, thread, route, size,
                                          alignment, address);
}

/* Shared registered-thread C path. This keeps the class-specialized inline
 * helper available to C++ while preventing semantic wrappers from cloning the
 * complete allocation dispatch machinery. */
NALLOC_NOINLINE nalloc_allocation_result nalloc_allocation_allocate_registered(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t size, size_t alignment, uintptr_t *address);

/* Defensive explicit-context boundary. A zero request is normalized to one
 * byte; malformed alignment or context is rejected without changing output. */
NALLOC_NOINLINE NALLOC_COLD nalloc_allocation_result
nalloc_allocation_try_allocate(const nalloc_allocation_runtime *runtime,
                               nalloc_thread *thread, size_t size,
                               size_t alignment, uintptr_t *address);

/* Valid live pointer contract. Null is an OK no-op. The small route reads one
 * dense descriptor then modifies only owner-local or isolated remote state. */
nalloc_allocation_result
nalloc_allocation_deallocate(const nalloc_allocation_runtime *runtime,
                             nalloc_thread *thread, uintptr_t address);
/* Same trusted contract with the payload page already derived by a public
 * fixed-window boundary. This avoids repeating address-to-page arithmetic. */
NALLOC_NOINLINE nalloc_allocation_result nalloc_allocation_deallocate_page(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    uintptr_t address, nalloc_page_id page);

#if !defined(__cplusplus)
/* Slab publication prepares one immutable dense return route per payload page.
 * A live-page caller consumes that route directly; false identifies another
 * allocation regime and leaves all allocator state unchanged. */
static inline bool nalloc_allocation_try_deallocate_slab_page(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    uintptr_t address, nalloc_page_id page) {
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&runtime->small->layout->geometry, page);
  // Descriptor publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  if (nalloc_page_descriptor_kind(descriptor) != NALLOC_PAGE_KIND_SLAB) {
    return false;
  }
  nalloc_small_deallocate_described(thread, runtime->small->layout, address,
                                    page, descriptor);
  return true;
}
#endif

NALLOC_NOINLINE NALLOC_COLD nalloc_allocation_result
nalloc_allocation_try_deallocate(const nalloc_allocation_runtime *runtime,
                                 nalloc_thread *thread, uintptr_t address);

/* Exact live allocation base; output is class stride for slabs and the
 * committed page-rounded span for medium/large allocations. No payload byte
 * is accessed. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_allocation_try_usable_size(const nalloc_allocation_runtime *runtime,
                                  uintptr_t address, size_t *usable_size);

/* C-semantic trusted-runtime operations. Calloc still checks count
 * multiplication because it is part of the API contract, then zeroes only
 * user-visible bytes unless immediate medium/large publication proves the
 * complete fresh lifetime zero. Reallocate preserves output and the old
 * allocation when replacement allocation fails; capacity-contained changes
 * return the same address without payload access. Aligned allocation validates
 * the C size-multiple rule; POSIX alignment validates its pointer-size rule. */
NALLOC_NOINLINE nalloc_allocation_result nalloc_allocation_calloc(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t count, size_t size, uintptr_t *address);
NALLOC_NOINLINE nalloc_allocation_result nalloc_allocation_reallocate(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    uintptr_t old_address, size_t size, uintptr_t *address);
NALLOC_NOINLINE nalloc_allocation_result nalloc_allocation_aligned_alloc(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t alignment, size_t size, uintptr_t *address);
NALLOC_NOINLINE nalloc_allocation_result nalloc_allocation_posix_memalign(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t alignment, size_t size, uintptr_t *address);

/* Defensive variants additionally validate complete runtime/thread and old
 * pointer state. */
NALLOC_NOINLINE NALLOC_COLD nalloc_allocation_result
nalloc_allocation_try_calloc(const nalloc_allocation_runtime *runtime,
                             nalloc_thread *thread, size_t count, size_t size,
                             uintptr_t *address);
NALLOC_NOINLINE NALLOC_COLD nalloc_allocation_result
nalloc_allocation_try_reallocate(const nalloc_allocation_runtime *runtime,
                                 nalloc_thread *thread, uintptr_t old_address,
                                 size_t size, uintptr_t *address);
NALLOC_NOINLINE NALLOC_COLD nalloc_allocation_result
nalloc_allocation_try_aligned_alloc(const nalloc_allocation_runtime *runtime,
                                    nalloc_thread *thread, size_t alignment,
                                    size_t size, uintptr_t *address);
NALLOC_NOINLINE NALLOC_COLD nalloc_allocation_result
nalloc_allocation_try_posix_memalign(const nalloc_allocation_runtime *runtime,
                                     nalloc_thread *thread, size_t alignment,
                                     size_t size, uintptr_t *address);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
