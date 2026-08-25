#ifndef NALLOC_INTERNAL_SMALL_RUNTIME_H
#define NALLOC_INTERNAL_SMALL_RUNTIME_H

#include "nalloc/internal/active_slab.h"
#include "nalloc/internal/owner_domain.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_SMALL_THREAD_BYTES ((size_t)UINT16_C(416))
#define NALLOC_SMALL_RUNTIME_BYTES                                             \
  (sizeof(void *) * (size_t)UINT8_C(4) + (size_t)UINT8_C(8))

typedef uint8_t nalloc_small_thread_state;

#define NALLOC_SMALL_THREAD_UNINITIALIZED UINT8_C(0)
#define NALLOC_SMALL_THREAD_INACTIVE UINT8_C(1)
#define NALLOC_SMALL_THREAD_REGISTERED UINT8_C(2)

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
  const nalloc_vm_backend *backend;
  const nalloc_slab_density_policy *density;
  uint32_t claim_attempt_budget;
  uint32_t reserved;
} nalloc_small_runtime;

/* Exclusively owner-thread mutable. The active array intentionally remains at
 * offset zero for the eventual TLS wrapper. */
typedef struct {
  nalloc_active_slab_table active;
  nalloc_owner_domain domain;
  uint32_t next_group;
  uint16_t next_local;
  nalloc_small_thread_state state;
  uint8_t reserved;
} nalloc_small_thread;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_small_result) == 2U);
static_assert(sizeof(nalloc_small_runtime) == NALLOC_SMALL_RUNTIME_BYTES);
static_assert(sizeof(nalloc_small_thread) == NALLOC_SMALL_THREAD_BYTES);
static_assert(offsetof(nalloc_small_thread, active) == 0U);
#else
_Static_assert(sizeof(nalloc_small_result) == 2U,
               "small-runtime outcomes remain compact");
_Static_assert(sizeof(nalloc_small_runtime) == NALLOC_SMALL_RUNTIME_BYTES,
               "runtime context contains four pointers and two words");
_Static_assert(sizeof(nalloc_small_thread) == NALLOC_SMALL_THREAD_BYTES,
               "small thread state has a fixed 416-byte footprint");
_Static_assert(offsetof(nalloc_small_thread, active) == 0U,
               "active IDs remain first for the hot allocation path");
#endif

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_runtime_is_canonical(const nalloc_small_runtime *runtime);
/* Initialize only fresh storage or a thread state whose close completed. */
bool nalloc_small_thread_initialize(nalloc_small_thread *thread);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_thread_is_canonical(const nalloc_small_runtime *runtime,
                                 const nalloc_small_thread *thread);

NALLOC_NOINLINE NALLOC_COLD nalloc_small_result
nalloc_small_thread_register(const nalloc_small_runtime *runtime,
                             uint16_t start_slot, nalloc_small_thread *thread);

/* Requires a registered canonical thread and a size in the generated small
 * regime. False leaves output unchanged and requires the cold refill path. */
static inline bool
nalloc_small_allocate_unchecked(nalloc_small_thread *thread,
                                const nalloc_geometry_layout *layout,
                                size_t size, uintptr_t *address) {
  return nalloc_active_slab_allocate_unchecked(
      &thread->active, layout, nalloc_size_class_map_small(size), address);
}

NALLOC_NOINLINE NALLOC_COLD nalloc_small_result nalloc_small_allocate_slow(
    const nalloc_small_runtime *runtime, nalloc_small_thread *thread,
    size_t size, uintptr_t *address);

/* Normal refill after the inline attempt failed. Requires the same registered
 * canonical-thread and supported-small-size contract already established by
 * the runtime dispatcher; unlike the checked boundary it does not rescan the
 * complete owner domain. */
NALLOC_NOINLINE nalloc_small_result nalloc_small_allocate_refill_unchecked(
    const nalloc_small_runtime *runtime, nalloc_small_thread *thread,
    size_t size, uintptr_t *address);

/* Valid live same-owner slab pointer contract. All routing and bookkeeping
 * remain in external metadata; no payload byte is accessed. */
static inline void
nalloc_small_deallocate_unchecked(nalloc_small_thread *thread,
                                  const nalloc_geometry_layout *layout,
                                  uintptr_t address) {
  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout->geometry, address);
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor_unchecked(&layout->geometry, page);
  // Descriptor publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_page_id anchor = nalloc_geometry_page_id_in_same_chunk_unchecked(
      page, nalloc_page_descriptor_slab_anchor(descriptor));
  nalloc_active_slab_return_local_unchecked(&thread->active, layout, size_class,
                                            anchor, address);
}

/* Valid live slab object contract. Routes same-owner returns to owner-local
 * state and cross-owner returns to one release RMW in the isolated remote
 * shadow. The freeing thread must be registered but does not otherwise mutate
 * its own state. */
void nalloc_small_deallocate_routed_unchecked(
    nalloc_small_thread *thread, const nalloc_geometry_layout *layout,
    uintptr_t address);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_deallocate_checked(const nalloc_small_runtime *runtime,
                                nalloc_small_thread *thread, uintptr_t address);

/* Close drains each bounded external remote record, proves that every described
 * allocation is an empty slab, then retires slabs/chunks and finally releases
 * the owner-domain slot. */
NALLOC_NOINLINE NALLOC_COLD nalloc_small_result nalloc_small_thread_close(
    const nalloc_small_runtime *runtime, nalloc_small_thread *thread);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
