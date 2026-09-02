#ifndef NALLOC_INTERNAL_SMALL_RUNTIME_H
#define NALLOC_INTERNAL_SMALL_RUNTIME_H

#include "nalloc/internal/large_runtime.h"
#include "nalloc/internal/owner_domain.h"
#include "nalloc/internal/slab.h"
#include "nalloc/internal/small_slabs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_THREAD_BYTES ((size_t)UINT16_C(448))
#define NALLOC_SMALL_REAPER_BYTES ((size_t)UINT8_C(88))
#define NALLOC_SMALL_RUNTIME_BYTES                                             \
  (sizeof(void *) * (size_t)UINT8_C(6) + (size_t)UINT8_C(8))

typedef uint8_t nalloc_thread_state;

#define NALLOC_THREAD_UNINITIALIZED UINT8_C(0)
#define NALLOC_THREAD_INACTIVE UINT8_C(1)
#define NALLOC_THREAD_REGISTERED UINT8_C(2)

typedef uint8_t nalloc_small_reaper_state;

#define NALLOC_SMALL_REAPER_INACTIVE UINT8_C(0)
#define NALLOC_SMALL_REAPER_CLAIMED UINT8_C(1)

typedef uint8_t nalloc_small_outcome;

#define NALLOC_SMALL_OK UINT8_C(0)
#define NALLOC_SMALL_UNSUPPORTED_SIZE UINT8_C(1)
#define NALLOC_SMALL_UNAVAILABLE UINT8_C(2)
#define NALLOC_SMALL_RETRYABLE UINT8_C(3)
#define NALLOC_SMALL_QUARANTINED UINT8_C(4)
#define NALLOC_SMALL_FAILED UINT8_C(5)
#define NALLOC_SMALL_NOT_EMPTY UINT8_C(6)
#define NALLOC_SMALL_INVALID UINT8_C(7)

typedef struct {
  nalloc_small_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_small_result;

/* Read-only after publication. Density points to exactly C40 canonical policy
 * records. The node pool, geometry, and backend outlive every registered
 * thread using this context. */
typedef struct {
  const nalloc_geometry_layout *layout;
  const nalloc_node_pool *pool;
  nalloc_node_maintenance *maintenance;
  const nalloc_vm_backend *backend;
  const nalloc_small_slab_density_policy *density;
  const nalloc_large_runtime *large;
  uint32_t claim_attempt_budget;
  uint32_t reserved;
} nalloc_small_runtime;

/* Exclusively owner-thread mutable. The small-slab array intentionally remains
 * at offset zero for the eventual TLS wrapper. */
typedef struct {
  nalloc_small_slabs small;
  nalloc_large_active large_active;
  nalloc_owner_domain domain;
  uint32_t next_group;
  uint16_t next_local;
  nalloc_thread_state state;
  uint8_t reserved;
} nalloc_thread;

/* Cold caller-owned progress state. A reaper that encounters a closing domain
 * with an outstanding publisher retains its exact arena/token here so a later
 * call can resume without global waiting or hidden allocation. */
typedef struct {
  nalloc_owner_domain domain;
  nalloc_small_reaper_state state;
  uint8_t reserved[7];
} nalloc_small_reaper;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_small_result) == 2U);
static_assert(sizeof(nalloc_small_runtime) == NALLOC_SMALL_RUNTIME_BYTES);
static_assert(sizeof(nalloc_thread) == NALLOC_THREAD_BYTES);
static_assert(sizeof(nalloc_small_reaper) == NALLOC_SMALL_REAPER_BYTES);
static_assert(offsetof(nalloc_thread, small) == 0U);
#else
_Static_assert(sizeof(nalloc_small_result) == 2U,
               "small-runtime outcomes remain compact");
_Static_assert(sizeof(nalloc_small_runtime) == NALLOC_SMALL_RUNTIME_BYTES,
               "runtime context contains six pointers and two words");
_Static_assert(sizeof(nalloc_thread) == NALLOC_THREAD_BYTES,
               "small thread state has a fixed compact footprint");
_Static_assert(sizeof(nalloc_small_reaper) == NALLOC_SMALL_REAPER_BYTES,
               "small reaper retains one compact owner domain");
_Static_assert(offsetof(nalloc_thread, small) == 0U,
               "small-slab references remain first for allocation");
#endif

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_runtime_is_canonical(const nalloc_small_runtime *runtime);
/* Initialize only fresh storage or a thread state whose close completed. */
bool nalloc_thread_initialize(nalloc_thread *thread);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_thread_is_canonical(const nalloc_small_runtime *runtime,
                           const nalloc_thread *thread);

NALLOC_NOINLINE NALLOC_COLD nalloc_small_result
nalloc_thread_register(const nalloc_small_runtime *runtime, uint16_t start_slot,
                       nalloc_thread *thread);

/* Requires a registered canonical thread and a size in the generated small
 * regime. False leaves output unchanged and requires the cold refill path. */
static inline bool nalloc_small_allocate(nalloc_thread *thread,
                                         const nalloc_geometry_layout *layout,
                                         size_t size, uintptr_t *address) {
  return nalloc_small_slabs_allocate(
      &thread->small, layout, nalloc_size_class_map_small(size), address);
}

/* Canonical-class variant used by policy dispatch and the future fixed-class
 * C++ path. It avoids mapping an already classified request a second time. */
static inline bool
nalloc_small_allocate_class(nalloc_thread *thread,
                            const nalloc_geometry_layout *layout,
                            nalloc_class_id size_class, uintptr_t *address) {
  return nalloc_small_slabs_allocate_cached(&thread->small, layout, size_class,
                                            address);
}

/* Normal refill after the inline attempt failed. The shared allocation
 * dispatcher has already validated the owner epoch and classified the request;
 * the transition therefore consumes the class directly instead of remapping.
 * If the fixed owner arena is full and has no suitable page range, one bounded
 * metadata-only pass retires empty slabs across classes before hard capacity.
 */
NALLOC_NOINLINE nalloc_small_result nalloc_small_allocate_class_transition(
    const nalloc_small_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, uintptr_t *address);
/* Bitmap exhaustion was established by the caller. This enters refill at the
 * next reusable slab while retaining the ordinary remote-drain fallback. */
NALLOC_NOINLINE nalloc_small_result nalloc_small_allocate_class_exhausted(
    const nalloc_small_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, uintptr_t *address);

/* Valid live same-owner slab pointer contract. All routing and bookkeeping
 * remain in external metadata; no payload byte is accessed. */
static inline void nalloc_small_deallocate(nalloc_thread *thread,
                                           const nalloc_geometry_layout *layout,
                                           uintptr_t address) {
  const nalloc_page_id page =
      nalloc_geometry_page_id(&layout->geometry, address);
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&layout->geometry, page);
  // Descriptor publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_page_id anchor = nalloc_geometry_page_id_in_same_chunk(
      page, nalloc_page_descriptor_slab_anchor(descriptor));
  if (!nalloc_small_slabs_return_slab(&thread->small, layout, size_class,
                                      anchor, address)) {
    nalloc_small_slabs_return_queued(&thread->small, layout, size_class, anchor,
                                     address);
  }
}

/* Valid live slab object contract with descriptor routing already performed.
 * This is shared by the regime dispatcher and the address-only boundary so a
 * generic free does not repeat payload-to-shadow arithmetic or descriptor
 * loads after it identifies a slab. */
#if !defined(__cplusplus)
static inline void nalloc_small_deallocate_described(
    nalloc_thread *thread, const nalloc_geometry_layout *layout,
    uintptr_t address, nalloc_page_id page, nalloc_page_descriptor descriptor) {
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_page_id anchor = nalloc_geometry_page_id_in_same_chunk(
      page, nalloc_page_descriptor_slab_anchor(descriptor));
  if (nalloc_small_slabs_return_slab(&thread->small, layout, size_class, anchor,
                                     address)) {
    return;
  }
  if (nalloc_owner_token_equal(nalloc_page_descriptor_slab_owner(descriptor),
                               thread->domain.arena.owner)) {
    nalloc_small_slabs_return_queued(&thread->small, layout, size_class, anchor,
                                     address);
    return;
  }
  nalloc_small_slab_return_remote(layout, size_class, anchor, address);
}
#endif

/* Valid live slab object contract. Routes same-owner returns to owner-local
 * state and cross-owner returns to one release RMW in the isolated remote
 * shadow. The freeing thread must be registered but does not otherwise mutate
 * its own state. */
void nalloc_small_deallocate_routed(nalloc_thread *thread,
                                    const nalloc_geometry_layout *layout,
                                    uintptr_t address);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_try_deallocate(const nalloc_small_runtime *runtime,
                            nalloc_thread *thread, uintptr_t address);

/* Trusted registered-owner safe point. Reconciles current variable containers,
 * drains external slab return bitmaps, and retires at most one proved-empty
 * slab per class while preserving live allocations and stable ownership. */
NALLOC_NOINLINE NALLOC_COLD nalloc_small_result nalloc_thread_retire_empty(
    const nalloc_small_runtime *runtime, nalloc_thread *thread);

/* Close drains each bounded external remote record, proves that every described
 * allocation is an empty slab, then retires slabs/chunks and finally releases
 * the owner-domain slot. */
NALLOC_NOINLINE NALLOC_COLD nalloc_small_result
nalloc_thread_close(const nalloc_small_runtime *runtime, nalloc_thread *thread);

/* The caller has made this registered thread quiescent. Slabs and chunks stay
 * under the immutable stable token; successful abandonment discards only the
 * private compact thread view and remains discoverable even if hint signaling
 * was interrupted. */
NALLOC_NOINLINE NALLOC_COLD nalloc_small_result nalloc_thread_abandon(
    const nalloc_small_runtime *runtime, nalloc_thread *thread);

bool nalloc_small_reaper_initialize(nalloc_small_reaper *reaper);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_reaper_is_canonical(const nalloc_small_runtime *runtime,
                                 const nalloc_small_reaper *reaper);

/* Claims at most one abandoned stable domain. Live slabs and medium runs are
 * reconciled but never made allocatable by the reaper: the domain is
 * republished ABANDONED until all objects have returned. Proved-empty
 * allocations/chunks are retired and the slot is closed. RETRYABLE preserves
 * CLAIMED progress for a later call. */
NALLOC_NOINLINE NALLOC_COLD nalloc_small_result nalloc_small_reaper_try_reclaim(
    const nalloc_small_runtime *runtime, nalloc_small_reaper *reaper,
    uint8_t start_group, uint8_t group_budget);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
