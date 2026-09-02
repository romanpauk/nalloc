#ifndef NALLOC_INTERNAL_PAGE_SLOT_H
#define NALLOC_INTERNAL_PAGE_SLOT_H

#include "nalloc/internal/extent_pool.h"
#include "nalloc/internal/page_container.h"
#include "nalloc/internal/slab_plane.h"
#include "nalloc/internal/slot_range_descriptor.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_PAGE_SLOT_RUNTIME_BYTES (sizeof(void *) * (size_t)UINT8_C(3))
#define NALLOC_PAGE_SLOT_MEDIUM_CONTAINER_BYTES ((size_t)UINT32_C(2097152))
#define NALLOC_PAGE_SLOT_CONTAINER_BYTES ((size_t)UINT32_C(16777216))
#define NALLOC_PAGE_SLOT_REUSE_SCAN_BUDGET UINT8_C(4)
#define NALLOC_PAGE_SLOT_LOCAL_COALESCE_LIMIT UINT8_C(16)
#define NALLOC_PAGE_SLOT_CURSOR_BYTES ((size_t)UINT8_C(24))
#define NALLOC_PAGE_CONTAINER_POLICY_BYTES NALLOC_CACHE_LINE_BYTES
#define NALLOC_PAGE_CONTAINER_REUSE_CAPACITY                                   \
  ((uint32_t)NALLOC_EXTENT_POOL_GROUP_COUNT_MAX *                              \
   (uint32_t)NALLOC_EXTENT_CLASS_GROUP_CAPACITY)

typedef uint8_t nalloc_page_slot_outcome;
typedef uint8_t nalloc_page_backing_policy;

#define NALLOC_PAGE_SLOT_OK UINT8_C(0)
#define NALLOC_PAGE_SLOT_UNSUPPORTED_SIZE UINT8_C(1)
#define NALLOC_PAGE_SLOT_UNAVAILABLE UINT8_C(2)
#define NALLOC_PAGE_SLOT_RETRYABLE UINT8_C(3)
#define NALLOC_PAGE_SLOT_QUARANTINED UINT8_C(4)
#define NALLOC_PAGE_SLOT_FAILED UINT8_C(5)
#define NALLOC_PAGE_SLOT_INVALID UINT8_C(6)

#define NALLOC_PAGE_BACKING_DEFAULT UINT8_C(0)
#define NALLOC_PAGE_BACKING_PREFER_HUGE UINT8_C(1)
#define NALLOC_PAGE_BACKING_AVOID_HUGE UINT8_C(2)

typedef struct {
  nalloc_page_slot_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_page_slot_status;

/* Read-only after publication. Group/extent cursors and the metadata claimant
 * token remain caller-owned policy. */
typedef struct {
  const nalloc_geometry_layout *layout;
  nalloc_extent_pool *pool;
  const nalloc_vm_backend *backend;
} nalloc_page_slot_runtime;

/* Owner-private cursor page-slot range. Biased references make a zeroed
 * record naturally exhausted before thread registration. */
typedef struct {
  nalloc_slab_cursor cursor;
  nalloc_slab_ref container;
  nalloc_slab_ref reuse_head;
  nalloc_slab_ref reuse_tail;
  uint32_t local_return_count;
} nalloc_page_slot_cursor;

/* Cold owner-only state stored in one otherwise unused external local record.
 * Remote writers never select or modify this cache line. */
typedef struct {
  NALLOC_ALIGNAS(64) nalloc_slab_ref next_reuse;
  uint32_t page_count;
  uint32_t generation;
  uint8_t linked;
  uint8_t shared;
  uint8_t slab_huge_advice_done;
  uint8_t reserved[49];
} nalloc_page_container_policy;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_page_slot_status) == 2U);
static_assert(sizeof(nalloc_page_slot_runtime) ==
              NALLOC_PAGE_SLOT_RUNTIME_BYTES);
static_assert(sizeof(nalloc_page_slot_cursor) == NALLOC_PAGE_SLOT_CURSOR_BYTES);
static_assert(sizeof(nalloc_page_container_policy) ==
              NALLOC_PAGE_CONTAINER_POLICY_BYTES);
static_assert(alignof(nalloc_page_container_policy) == NALLOC_CACHE_LINE_BYTES);
#else
_Static_assert(sizeof(nalloc_page_slot_status) == 2U,
               "page-slot status values remain two bytes");
_Static_assert(sizeof(nalloc_page_slot_runtime) ==
                   NALLOC_PAGE_SLOT_RUNTIME_BYTES,
               "page-slot runtime contains only three pointers");
_Static_assert(sizeof(nalloc_page_slot_cursor) == NALLOC_PAGE_SLOT_CURSOR_BYTES,
               "page-slot cursor remains six compact words");
_Static_assert(sizeof(nalloc_page_container_policy) ==
                   NALLOC_PAGE_CONTAINER_POLICY_BYTES,
               "inactive container policy occupies one owner-only line");
_Static_assert(_Alignof(nalloc_page_container_policy) ==
                   NALLOC_CACHE_LINE_BYTES,
               "inactive container policy remains isolated");
#endif

bool nalloc_page_slot_cursor_initialize(nalloc_page_slot_cursor *cursor);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_slot_cursor_is_canonical(const nalloc_page_slot_runtime *runtime,
                                     nalloc_owner_token owner,
                                     const nalloc_page_slot_cursor *cursor);

/* The transition established all descriptor metadata and bounded the page-ID
 * and address arithmetic. Normal page alignment has no alignment adjustment. */
// Request parameters deliberately retain the allocator API's size/alignment.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static NALLOC_ALWAYS_INLINE bool
nalloc_page_slot_allocate(const nalloc_page_slot_runtime *runtime,
                          nalloc_page_slot_cursor *cursor, uint32_t page_count,
                          size_t size, size_t alignment, uintptr_t *address) {
  nalloc_page_id first = nalloc_page_id_invalid();
  if (!nalloc_slab_cursor_take_high(&cursor->cursor, page_count, &first)) {
    return false;
  }
  const uintptr_t payload =
      nalloc_geometry_page_address(&runtime->layout->geometry, first);
  if (alignment > NALLOC_EXTENT_PAGE_BYTES &&
      (payload & ((uintptr_t)alignment - (uintptr_t)1U)) != 0U) {
    cursor->cursor.next_slot.value += page_count;
    cursor->cursor.available_slots += page_count;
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
nalloc_page_slot_coalesce_local_returns(const nalloc_geometry_layout *layout,
                                        nalloc_page_slot_cursor *cursor);

/* A valid live slot-range descriptor and exact nonzero cursor-frontier page
 * identify the owner's most recent variable allocation. An exhausted cursor
 * record has the zero frontier, which geometry never returns as a live payload
 * page, so the frontier comparison is also the epoch signal. Misses leave the
 * owner-local cursor unchanged. */
static NALLOC_ALWAYS_INLINE bool
nalloc_page_slot_return(const nalloc_geometry_layout *layout,
                        nalloc_page_slot_cursor *cursor, nalloc_page_id page,
                        nalloc_page_descriptor descriptor) {
  const uint32_t page_count =
      nalloc_page_descriptor_slot_range_slot_count(descriptor);
  if (!nalloc_slab_cursor_restore_high(&cursor->cursor, page, page_count)) {
    return false;
  }
  nalloc_slot_range_descriptor_retire(layout, page);
  if (cursor->local_return_count != 0U) {
    nalloc_page_slot_coalesce_local_returns(layout, cursor);
  }
  return true;
}

/* Backing policy is a best-effort cold VM hint. It never changes allocation
 * geometry or the repeated cursor-container path. */
NALLOC_NOINLINE nalloc_page_slot_status nalloc_page_slot_transition(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_slot_cursor *cursor, size_t container_min_bytes,
    nalloc_page_backing_policy backing_policy, uint32_t page_count, size_t size,
    size_t alignment, uintptr_t *address);

/* Cold fixed-slab backing from the same untyped 16-MiB containers. The
 * returned range never crosses a geometry chunk. Its descriptor remains the
 * allocation-form authority after the caller publishes the slab. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_slot_status
nalloc_page_slot_reserve_slab(const nalloc_page_slot_runtime *runtime,
                              nalloc_owner_token owner,
                              nalloc_page_slot_cursor *cursor,
                              uint16_t page_count, nalloc_page_id *first);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_slot_return_slab(const nalloc_page_slot_runtime *runtime,
                             nalloc_page_id first, uint16_t page_count);

#if !defined(__cplusplus)
static inline void nalloc_page_slot_deallocate_described(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    nalloc_page_slot_cursor *cursor, nalloc_page_id page,
    nalloc_page_descriptor descriptor) {
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(page);
  const nalloc_page_id control = nalloc_page_id_make(
      (chunk.value << NALLOC_CHUNK_PAGE_SHIFT) + UINT32_C(1));
  const nalloc_slab_head *const head = nalloc_slab_head_record(layout, control);
  const uint16_t start_slot = nalloc_geometry_page_in_chunk(page).value;
  if (nalloc_owner_token_equal(head->owner, owner)) {
    if (nalloc_page_slot_return(layout, cursor, page, descriptor)) {
      return;
    }
    nalloc_slab_return_local(nalloc_slab_local_record(layout, control),
                             start_slot);
    if (!nalloc_slab_ref_is_exhausted(cursor->container)) {
      const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
      if (page.value - container.value < NALLOC_PAGE_CONTAINER_PAGES &&
          cursor->local_return_count < NALLOC_PAGE_CONTAINER_PAGES) {
        ++cursor->local_return_count;
      }
    }
    return;
  }
  nalloc_slab_return_remote_inline(nalloc_slab_remote_record(layout, control),
                                   start_slot);
}
#endif

NALLOC_NOINLINE NALLOC_COLD nalloc_page_slot_status
nalloc_page_slot_try_deallocate(const nalloc_page_slot_runtime *runtime,
                                nalloc_owner_token owner, uintptr_t address);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_slot_usable_size(const nalloc_page_slot_runtime *runtime,
                             uintptr_t address, size_t *usable_size);

/* The live owner deactivates its bound container, then walks only its
 * complete owner-local reuse chain. The chain remains usable for later
 * allocation; proved-empty containers are unlinked after exact retirement. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_slot_status
nalloc_page_slot_reconcile_owner(const nalloc_page_slot_runtime *runtime,
                                 nalloc_owner_token owner,
                                 nalloc_page_slot_cursor *cursor,
                                 bool *has_live);

/* One registered owner inspects a bounded FIFO prefix. Policy may preserve one
 * reuse entry as a reuse floor, preferring one without successful huge-page
 * preference.
 * Other containers larger than the remaining page budget and containers
 * proved live move to the tail.
 * Proved-empty containers retire through the normal publication protocol and
 * are offered to exact physical reclamation. Output is written for every
 * structurally valid pass, including zero progress, and is unchanged for
 * invalid input. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_slot_status
nalloc_page_slot_reclaim_empty_containers(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_slot_cursor *cursor, uint8_t container_limit,
    uint32_t page_limit, bool preserve_one, uint32_t *reclaimed_pages);

/* Abandoned recovery has no owner-local chain head. It therefore resolves the
 * immutable owner token across the shared pool once, drains matching external
 * return state, and retires matching empty containers. Live-owner maintenance
 * must use nalloc_page_slot_reconcile_owner instead. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_slot_status
nalloc_page_slot_reconcile_abandoned(const nalloc_page_slot_runtime *runtime,
                                     nalloc_owner_token owner, bool *has_live);

/* Cold physical reclamation for one empty generated-extent_class extent. Policy
 * must supply its chunk-aligned anchor and a nonzero hard page cap. On success
 * the exact reclaimed prefix is written to distinct caller storage. No
 * allocation/free path invokes this. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_slot_status
nalloc_page_slot_reclaim_extent(const nalloc_page_slot_runtime *runtime,
                                nalloc_page_id anchor, uint32_t page_limit,
                                uint32_t *reclaimed_pages);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_slot_runtime_is_canonical(const nalloc_page_slot_runtime *runtime);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
