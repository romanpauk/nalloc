#ifndef NALLOC_INTERNAL_MEDIUM_RUNTIME_H
#define NALLOC_INTERNAL_MEDIUM_RUNTIME_H

#include "nalloc/internal/owner_domain.h"
#include "nalloc/internal/slab_plane.h"
#include "nalloc/internal/slot_range_descriptor.h"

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

/* Active medium consumer. Policy classified the request to a page count
 * once. A zero-filled active record is naturally exhausted; otherwise one
 * capacity branch consumes owner-local range state of any medium shape. */
static NALLOC_ALWAYS_INLINE bool
nalloc_medium_allocate_active(const nalloc_medium_runtime *runtime,
                              nalloc_slab_cursor *active, uint16_t page_count,
                              size_t size, uintptr_t *address) {
  nalloc_page_id first = nalloc_page_id_invalid();
  if (!nalloc_slab_take_slots(active, page_count, &first)) {
    return false;
  }
  nalloc_slot_range_descriptor_publish(runtime->layout, first, page_count,
                                       size);
  *address = nalloc_geometry_page_address(&runtime->layout->geometry, first);
  return true;
}

/* Out-of-line transition after the active attempt failed. It releases an
 * unusable tail, drains isolated slabs, selects another sufficiently long
 * range, or prepares a new slab. There is no per-allocation page-run
 * fallback. */
NALLOC_NOINLINE nalloc_medium_result nalloc_medium_allocate_transition(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner,
    nalloc_slab_cursor *active, uint32_t start_group, uint16_t start_local,
    uint16_t page_count, size_t size, uintptr_t *address);

#if !defined(__cplusplus)
/* Valid live slot-range contract after dense descriptor routing. The head
 * is immutable while published. A local return touches only the owner line;
 * a remote return performs one release OR on the isolated remote line. */
static inline void nalloc_medium_deallocate_described(
    const nalloc_geometry_layout *layout, nalloc_owner_token current_owner,
    nalloc_slab_cursor *active, nalloc_page_id page,
    nalloc_page_descriptor descriptor) {
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(page);
  const nalloc_page_id anchor =
      nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  const nalloc_slab_head *const head = nalloc_slab_head_record(layout, anchor);
  const uint16_t start_slot = nalloc_geometry_page_in_chunk(page).value;
  if (nalloc_owner_token_equal(head->owner, current_owner)) {
    const uint32_t count =
        nalloc_page_descriptor_slot_range_slot_count(descriptor);
    if (nalloc_slab_restore_last(active, anchor, head->slot_count, page,
                                 count)) {
      nalloc_slot_range_descriptor_retire(layout, page);
      return;
    }
    nalloc_slab_return_local(nalloc_slab_local_record(layout, anchor),
                             start_slot);
    return;
  }
  nalloc_slab_return_remote_inline(nalloc_slab_remote_record(layout, anchor),
                                   start_slot);
}
#endif

NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result nalloc_medium_try_deallocate(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *current_owner,
    uintptr_t address);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_medium_usable_size(const nalloc_medium_runtime *runtime,
                          uintptr_t address, size_t *usable_size);

/* Cold abandoned-owner composition drains and classifies every slot range
 * in the bounded owner arena. A live or in-flight remote return sets has_live;
 * an all-empty domain leaves it false. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result
nalloc_medium_reconcile_abandoned(const nalloc_medium_runtime *runtime,
                                  nalloc_owner_domain *owner, bool *has_live);

/* Quiescent stable-owner variant used by explicit thread close. It may clear
 * the exact active ticket immediately before retiring an empty group. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result nalloc_medium_reconcile_owner(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner,
    nalloc_slab_cursor *active, bool *has_live);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
