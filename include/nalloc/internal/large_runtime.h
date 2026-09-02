#ifndef NALLOC_INTERNAL_LARGE_RUNTIME_H
#define NALLOC_INTERNAL_LARGE_RUNTIME_H

#include "nalloc/internal/large_pool.h"
#include "nalloc/internal/page_container.h"
#include "nalloc/internal/slab_plane.h"
#include "nalloc/internal/slot_range_descriptor.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_LARGE_RUNTIME_BYTES (sizeof(void *) * (size_t)UINT8_C(3))
#define NALLOC_MEDIUM_CONTAINER_MIN_BYTES ((size_t)UINT32_C(2097152))
#define NALLOC_LARGE_CONTAINER_MIN_BYTES ((size_t)UINT32_C(16777216))
#define NALLOC_LARGE_CANDIDATE_SCAN_BUDGET UINT8_C(4)
#define NALLOC_LARGE_LOCAL_COALESCE_LIMIT UINT8_C(16)
#define NALLOC_LARGE_ACTIVE_BYTES ((size_t)UINT8_C(24))
#define NALLOC_LARGE_CONTAINER_POLICY_BYTES NALLOC_CACHE_LINE_BYTES
#define NALLOC_LARGE_CONTAINER_CHAIN_CAPACITY                                  \
  ((uint32_t)NALLOC_LARGE_POOL_GROUP_COUNT_MAX *                               \
   (uint32_t)NALLOC_LARGE_ZONE_GROUP_CAPACITY)

typedef uint8_t nalloc_large_outcome;
typedef uint8_t nalloc_large_backing_policy;

#define NALLOC_LARGE_OK UINT8_C(0)
#define NALLOC_LARGE_UNSUPPORTED_SIZE UINT8_C(1)
#define NALLOC_LARGE_UNAVAILABLE UINT8_C(2)
#define NALLOC_LARGE_RETRYABLE UINT8_C(3)
#define NALLOC_LARGE_QUARANTINED UINT8_C(4)
#define NALLOC_LARGE_FAILED UINT8_C(5)
#define NALLOC_LARGE_INVALID UINT8_C(6)

#define NALLOC_LARGE_BACKING_DEFAULT UINT8_C(0)
#define NALLOC_LARGE_BACKING_PREFER_HUGE UINT8_C(1)
#define NALLOC_LARGE_BACKING_AVOID_HUGE UINT8_C(2)

typedef struct {
  nalloc_large_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_large_result;

/* Read-only after publication. Group/extent cursors and the metadata claimant
 * token remain caller-owned policy. */
typedef struct {
  const nalloc_geometry_layout *layout;
  nalloc_large_pool *pool;
  const nalloc_vm_backend *backend;
} nalloc_large_runtime;

/* Owner-private active page-slot range. Biased references make a zeroed
 * record naturally exhausted before thread registration. */
typedef struct {
  nalloc_slab_cursor cursor;
  nalloc_slab_ref container;
  nalloc_slab_ref candidate_head;
  nalloc_slab_ref candidate_tail;
  uint32_t local_return_count;
} nalloc_large_active;

/* Cold owner-only state stored in one otherwise unused external local record.
 * Remote writers never select or modify this cache line. */
typedef struct {
  NALLOC_ALIGNAS(64) nalloc_slab_ref next_candidate;
  uint32_t page_count;
  uint32_t generation;
  uint8_t linked;
  uint8_t shared;
  uint8_t slab_huge_advice_done;
  uint8_t reserved[49];
} nalloc_large_container_policy;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_large_result) == 2U);
static_assert(sizeof(nalloc_large_runtime) == NALLOC_LARGE_RUNTIME_BYTES);
static_assert(sizeof(nalloc_large_active) == NALLOC_LARGE_ACTIVE_BYTES);
static_assert(sizeof(nalloc_large_container_policy) ==
              NALLOC_LARGE_CONTAINER_POLICY_BYTES);
static_assert(alignof(nalloc_large_container_policy) ==
              NALLOC_CACHE_LINE_BYTES);
#else
_Static_assert(sizeof(nalloc_large_result) == 2U,
               "large results remain two bytes");
_Static_assert(sizeof(nalloc_large_runtime) == NALLOC_LARGE_RUNTIME_BYTES,
               "large runtime contains only three pointers");
_Static_assert(sizeof(nalloc_large_active) == NALLOC_LARGE_ACTIVE_BYTES,
               "large variable-run active state remains six compact words");
_Static_assert(sizeof(nalloc_large_container_policy) ==
                   NALLOC_LARGE_CONTAINER_POLICY_BYTES,
               "inactive container policy occupies one owner-only line");
_Static_assert(_Alignof(nalloc_large_container_policy) ==
                   NALLOC_CACHE_LINE_BYTES,
               "inactive container policy remains isolated");
#endif

bool nalloc_large_active_initialize(nalloc_large_active *active);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_active_is_canonical(const nalloc_large_runtime *runtime,
                                 nalloc_owner_token owner,
                                 const nalloc_large_active *active);

/* The transition established all descriptor metadata and bounded the page-ID
 * and address arithmetic. Normal page alignment has no alignment adjustment. */
// Request parameters deliberately retain the allocator API's size/alignment.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static NALLOC_ALWAYS_INLINE bool nalloc_large_allocate_active(
    const nalloc_large_runtime *runtime, nalloc_large_active *active,
    uint32_t page_count, size_t size, size_t alignment, uintptr_t *address) {
  nalloc_page_id first = nalloc_page_id_invalid();
  if (!nalloc_slab_cursor_take_high(&active->cursor, page_count, &first)) {
    return false;
  }
  const uintptr_t payload =
      nalloc_geometry_page_address(&runtime->layout->geometry, first);
  if (alignment > NALLOC_LARGE_ZONE_PAGE_BYTES &&
      (payload & ((uintptr_t)alignment - (uintptr_t)1U)) != 0U) {
    active->cursor.next_slot.value += page_count;
    active->cursor.available_slots += page_count;
    return false;
  }
  nalloc_slot_range_descriptor_publish(runtime->layout, first, page_count,
                                       size);
  *address = payload;
  return true;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

/* The owner restored the lowest live range and has older same-container
 * returns in external owner-local start bits. Fold at most the fixed limit of
 * adjacent descriptor-defined ranges into the cursor. */
NALLOC_NOINLINE void
nalloc_large_coalesce_local_returns(const nalloc_geometry_layout *layout,
                                    nalloc_large_active *active);

/* A valid live slot-range descriptor and exact nonzero cursor-frontier page
 * identify the owner's most recent variable allocation. An exhausted active
 * record has the zero frontier, which geometry never returns as a live payload
 * page, so the frontier comparison is also the epoch signal. Misses leave the
 * owner-local cursor unchanged. */
static NALLOC_ALWAYS_INLINE bool
nalloc_large_cursor_return(const nalloc_geometry_layout *layout,
                           nalloc_large_active *active, nalloc_page_id page,
                           nalloc_page_descriptor descriptor) {
  const uint32_t page_count =
      nalloc_page_descriptor_slot_range_slot_count(descriptor);
  if (!nalloc_slab_cursor_restore_high(&active->cursor, page, page_count)) {
    return false;
  }
  nalloc_slot_range_descriptor_retire(layout, page);
  if (active->local_return_count != 0U) {
    nalloc_large_coalesce_local_returns(layout, active);
  }
  return true;
}

/* Backing policy is a best-effort cold VM hint. It never changes allocation
 * geometry or the repeated active-container path. */
NALLOC_NOINLINE nalloc_large_result nalloc_large_allocate_transition(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, size_t container_min_bytes,
    nalloc_large_backing_policy backing_policy, uint32_t page_count,
    size_t size, size_t alignment, uintptr_t *address);

/* Cold fixed-slab backing from the same untyped 16-MiB containers. The
 * returned range never crosses a geometry chunk. Its descriptor remains the
 * allocation-form authority after the caller publishes the slab. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_result nalloc_large_reserve_slab_pages(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, uint16_t page_count, nalloc_page_id *first);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_return_slab_pages(const nalloc_large_runtime *runtime,
                               nalloc_page_id first, uint16_t page_count);

#if !defined(__cplusplus)
static inline void nalloc_large_deallocate_described(
    const nalloc_geometry_layout *layout, nalloc_owner_token current_owner,
    nalloc_large_active *active, nalloc_page_id page,
    nalloc_page_descriptor descriptor) {
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(page);
  const nalloc_page_id control = nalloc_page_id_make(
      (chunk.value << NALLOC_CHUNK_PAGE_SHIFT) + UINT32_C(1));
  const nalloc_slab_head *const head = nalloc_slab_head_record(layout, control);
  const uint16_t start_slot = nalloc_geometry_page_in_chunk(page).value;
  if (nalloc_owner_token_equal(head->owner, current_owner)) {
    if (nalloc_large_cursor_return(layout, active, page, descriptor)) {
      return;
    }
    nalloc_slab_return_local(nalloc_slab_local_record(layout, control),
                             start_slot);
    if (!nalloc_slab_ref_is_exhausted(active->container)) {
      const nalloc_page_id container = nalloc_slab_ref_page(active->container);
      if (page.value - container.value < NALLOC_PAGE_CONTAINER_PAGES &&
          active->local_return_count < NALLOC_PAGE_CONTAINER_PAGES) {
        ++active->local_return_count;
      }
    }
    return;
  }
  nalloc_slab_return_remote_inline(nalloc_slab_remote_record(layout, control),
                                   start_slot);
}
#endif

NALLOC_NOINLINE NALLOC_COLD nalloc_large_result nalloc_large_try_deallocate(
    const nalloc_large_runtime *runtime, nalloc_owner_token current_owner,
    uintptr_t address);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_usable_size(const nalloc_large_runtime *runtime, uintptr_t address,
                         size_t *usable_size);

/* The live owner deactivates its current container, then walks only its
 * complete owner-local candidate chain. The chain remains usable for later
 * allocation; proved-empty containers are unlinked after exact retirement. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_result nalloc_large_reconcile_owner(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, bool *has_live);

/* One registered owner inspects a bounded FIFO prefix. Policy may preserve one
 * candidate as a reuse floor, preferring one without successful huge-page
 * preference.
 * Other containers larger than the remaining page budget and containers
 * proved live move to the tail.
 * Proved-empty containers retire through the normal publication protocol and
 * are offered to exact physical reclamation. Output is written for every
 * structurally valid pass, including zero progress, and is unchanged for
 * invalid input. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_result
nalloc_large_reclaim_owner_empty_containers(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, uint8_t container_limit, uint32_t page_limit,
    bool preserve_one, uint32_t *reclaimed_pages);

/* Abandoned recovery has no owner-local chain head. It therefore resolves the
 * immutable owner token across the shared pool once, drains matching external
 * return state, and retires matching empty containers. Live-owner maintenance
 * must use nalloc_large_reconcile_owner instead. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_result
nalloc_large_reconcile_abandoned(const nalloc_large_runtime *runtime,
                                 nalloc_owner_token owner, bool *has_live);

/* Cold physical reclamation for one empty generated-zone extent. Policy must
 * supply its chunk-aligned anchor and a nonzero hard page cap. On success the
 * exact reclaimed prefix is written to distinct caller storage. No
 * allocation/free path invokes this. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_result nalloc_large_reclaim_extent(
    const nalloc_large_runtime *runtime, nalloc_page_id anchor,
    uint32_t page_limit, uint32_t *reclaimed_pages);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_runtime_is_canonical(const nalloc_large_runtime *runtime);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
