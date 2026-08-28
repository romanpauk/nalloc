#ifndef NALLOC_INTERNAL_LARGE_RUNTIME_H
#define NALLOC_INTERNAL_LARGE_RUNTIME_H

#include "nalloc/internal/large_pool.h"
#include "nalloc/internal/prepared_run_descriptor.h"
#include "nalloc/internal/unit_slab_plane.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_LARGE_RUNTIME_BYTES (sizeof(void *) * (size_t)UINT8_C(3))
#define NALLOC_LARGE_PREPARED_BYTES_MAX ((size_t)UINT32_C(16777216))
#define NALLOC_LARGE_CANDIDATE_SCAN_BUDGET UINT8_C(4)
#define NALLOC_LARGE_RUN_ACTIVE_BYTES ((size_t)UINT8_C(20))
#define NALLOC_LARGE_CONTAINER_POLICY_BYTES NALLOC_CACHE_LINE_BYTES

typedef uint8_t nalloc_large_outcome;

#define NALLOC_LARGE_OK UINT8_C(0)
#define NALLOC_LARGE_UNSUPPORTED_SIZE UINT8_C(1)
#define NALLOC_LARGE_UNAVAILABLE UINT8_C(2)
#define NALLOC_LARGE_RETRYABLE UINT8_C(3)
#define NALLOC_LARGE_QUARANTINED UINT8_C(4)
#define NALLOC_LARGE_FAILED UINT8_C(5)
#define NALLOC_LARGE_INVALID UINT8_C(6)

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

/* Owner-private prepared variable page range. Biased references make a zeroed
 * record naturally exhausted before thread registration. */
typedef struct {
  nalloc_prepared_run run;
  nalloc_active_ref container;
  nalloc_active_ref candidate_head;
  uint32_t live_count;
} nalloc_large_run_active;

/* Cold owner-only state stored in one otherwise unused external local record.
 * Remote writers never select or modify this cache line. */
typedef struct {
  NALLOC_ALIGNAS(64) nalloc_prepared_run run;
  nalloc_active_ref next_candidate;
  uint32_t live_count;
  uint32_t generation;
  uint8_t linked;
  uint8_t reserved[43];
} nalloc_large_container_policy;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_large_result) == 2U);
static_assert(sizeof(nalloc_large_runtime) == NALLOC_LARGE_RUNTIME_BYTES);
static_assert(sizeof(nalloc_large_run_active) == NALLOC_LARGE_RUN_ACTIVE_BYTES);
static_assert(sizeof(nalloc_large_container_policy) ==
              NALLOC_LARGE_CONTAINER_POLICY_BYTES);
static_assert(alignof(nalloc_large_container_policy) ==
              NALLOC_CACHE_LINE_BYTES);
#else
_Static_assert(sizeof(nalloc_large_result) == 2U,
               "large results remain two bytes");
_Static_assert(sizeof(nalloc_large_runtime) == NALLOC_LARGE_RUNTIME_BYTES,
               "large runtime contains only three pointers");
_Static_assert(sizeof(nalloc_large_run_active) == NALLOC_LARGE_RUN_ACTIVE_BYTES,
               "large variable-run active state remains five compact words");
_Static_assert(sizeof(nalloc_large_container_policy) ==
                   NALLOC_LARGE_CONTAINER_POLICY_BYTES,
               "inactive container policy occupies one owner-only line");
_Static_assert(_Alignof(nalloc_large_container_policy) ==
                   NALLOC_CACHE_LINE_BYTES,
               "inactive container policy remains isolated");
#endif

bool nalloc_large_run_active_initialize(nalloc_large_run_active *active);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_run_active_is_canonical(const nalloc_large_runtime *runtime,
                                     nalloc_owner_token owner,
                                     const nalloc_large_run_active *active);

/* The transition prepared all descriptor metadata and bounded the page-ID and
 * address arithmetic. Normal page alignment has no alignment adjustment. */
// Request parameters deliberately retain the allocator API's size/alignment.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static NALLOC_ALWAYS_INLINE bool nalloc_large_run_allocate_prepared_unchecked(
    const nalloc_large_runtime *runtime, nalloc_large_run_active *active,
    uint32_t page_count, size_t size, size_t alignment, uintptr_t *address) {
  if (!NALLOC_LIKELY(!nalloc_active_ref_is_exhausted(active->container))) {
    return false;
  }
  const uintptr_t next_address = nalloc_geometry_page_address_unchecked(
      &runtime->layout->geometry, active->run.next_page);
  uint32_t skipped_pages = 0U;
  if (alignment > NALLOC_LARGE_ZONE_PAGE_BYTES) {
    const uintptr_t mask = (uintptr_t)alignment - (uintptr_t)1U;
    const uintptr_t skip_bytes = ((uintptr_t)0U - next_address) & mask;
    skipped_pages =
        (uint32_t)(skip_bytes >> runtime->layout->geometry.page_shift);
  }
  const uint32_t remaining = active->run.remaining_pages;
  if (!NALLOC_LIKELY(skipped_pages <= remaining &&
                     page_count <= remaining - skipped_pages)) {
    return false;
  }
  const nalloc_page_id first =
      nalloc_page_id_make(active->run.next_page.value + skipped_pages);
  active->run.next_page.value = first.value + page_count;
  active->run.remaining_pages = remaining - skipped_pages - page_count;
  ++active->live_count;
  nalloc_prepared_run_descriptor_publish_unchecked(runtime->layout, first,
                                                   page_count, size);
  *address =
      nalloc_geometry_page_address_unchecked(&runtime->layout->geometry, first);
  return true;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

NALLOC_NOINLINE nalloc_large_result nalloc_large_run_allocate_transition(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_run_active *active, uint32_t page_count, size_t size,
    size_t alignment, uintptr_t *address);

#if !defined(__cplusplus)
static inline void nalloc_large_run_deallocate_described_unchecked(
    const nalloc_geometry_layout *layout, nalloc_owner_token current_owner,
    nalloc_large_run_active *active, nalloc_page_id page,
    nalloc_page_descriptor descriptor) {
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(page);
  const nalloc_page_id control = nalloc_page_id_make(
      (chunk.value << NALLOC_CHUNK_PAGE_SHIFT) + UINT32_C(1));
  const nalloc_unit_slab_head *const head =
      nalloc_unit_slab_head_record_unchecked(layout, control);
  const uint16_t start_cell =
      nalloc_geometry_page_in_chunk_unchecked(page).value;
  if (nalloc_owner_token_equal(head->owner, current_owner)) {
    if (!nalloc_active_ref_is_exhausted(active->container)) {
      const nalloc_page_id container =
          nalloc_active_ref_page_unchecked(active->container);
      const uint32_t consumed_pages =
          active->run.next_page.value - container.value;
      const uint32_t container_pages =
          consumed_pages + active->run.remaining_pages;
      const uint32_t page_count =
          nalloc_page_descriptor_prepared_run_page_count(descriptor);
      if (nalloc_prepared_run_try_rewind_unchecked(
              &active->run, container, container_pages, page, page_count)) {
        --active->live_count;
        nalloc_prepared_run_descriptor_retire_unchecked(layout, page);
        return;
      }
    }
    nalloc_unit_slab_return_local_unchecked(
        nalloc_unit_slab_local_record_unchecked(layout, control), start_cell);
    return;
  }
  nalloc_unit_slab_return_remote_unchecked_inline(
      nalloc_unit_slab_remote_record_unchecked(layout, control), start_cell);
}
#endif

NALLOC_NOINLINE NALLOC_COLD nalloc_large_result
nalloc_large_run_deallocate_checked(const nalloc_large_runtime *runtime,
                                    nalloc_owner_token current_owner,
                                    uintptr_t address);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_run_usable_size(const nalloc_large_runtime *runtime,
                             uintptr_t address, size_t *usable_size);

NALLOC_NOINLINE NALLOC_COLD nalloc_large_result
nalloc_large_run_reconcile_owner(const nalloc_large_runtime *runtime,
                                 nalloc_owner_token owner,
                                 nalloc_large_run_active *active,
                                 bool *has_live);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_runtime_is_canonical(const nalloc_large_runtime *runtime);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
