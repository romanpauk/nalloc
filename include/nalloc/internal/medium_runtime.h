#ifndef NALLOC_INTERNAL_MEDIUM_RUNTIME_H
#define NALLOC_INTERNAL_MEDIUM_RUNTIME_H

#include "nalloc/internal/owner_domain.h"
#include "nalloc/internal/prepared_run_descriptor.h"
#include "nalloc/internal/unit_slab_plane.h"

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

/* Prepared medium consumer. Policy classified the request to a page count
 * once. A zero-filled active record is naturally exhausted; otherwise one
 * capacity branch consumes owner-local range state of any medium shape. */
static NALLOC_ALWAYS_INLINE bool nalloc_medium_allocate_prepared_unchecked(
    const nalloc_medium_runtime *runtime, nalloc_unit_slab_active *active,
    uint16_t page_count, size_t size, uintptr_t *address) {
  nalloc_page_id first = nalloc_page_id_invalid();
  if (!nalloc_unit_slab_consume_unchecked(active, page_count, &first)) {
    return false;
  }
  nalloc_prepared_run_descriptor_publish_unchecked(runtime->layout, first,
                                                   page_count, size);
  *address =
      nalloc_geometry_page_address_unchecked(&runtime->layout->geometry, first);
  return true;
}

/* Out-of-line transition after the prepared attempt failed. It releases an
 * unusable tail, drains isolated unit slabs, selects another sufficiently long
 * range, or prepares a new unit slab. There is no per-allocation page-run
 * fallback. */
NALLOC_NOINLINE nalloc_medium_result nalloc_medium_allocate_prepared_transition(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner,
    nalloc_unit_slab_active *active, uint32_t start_group, uint16_t start_local,
    uint16_t page_count, size_t size, uintptr_t *address);

#if !defined(__cplusplus)
/* Valid live prepared-cell contract after dense descriptor routing. The head
 * is immutable while published. A local return touches only the owner line;
 * a remote return performs one release OR on the isolated remote line. */
static inline void nalloc_medium_prepared_deallocate_described_unchecked(
    const nalloc_geometry_layout *layout, nalloc_owner_token current_owner,
    nalloc_unit_slab_active *active, nalloc_page_id page,
    nalloc_page_descriptor descriptor) {
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(page);
  const nalloc_page_id anchor =
      nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  const nalloc_unit_slab_head *const head =
      nalloc_unit_slab_head_record_unchecked(layout, anchor);
  const uint16_t start_cell =
      nalloc_geometry_page_in_chunk_unchecked(page).value;
  if (nalloc_owner_token_equal(head->owner, current_owner)) {
    const uint32_t count =
        nalloc_page_descriptor_prepared_run_page_count(descriptor);
    if (nalloc_unit_slab_try_rewind_unchecked(active, anchor, head->cell_count,
                                              page, count)) {
      nalloc_prepared_run_descriptor_retire_unchecked(layout, page);
      return;
    }
    nalloc_unit_slab_return_local_unchecked(
        nalloc_unit_slab_local_record_unchecked(layout, anchor), start_cell);
    return;
  }
  nalloc_unit_slab_return_remote_unchecked_inline(
      nalloc_unit_slab_remote_record_unchecked(layout, anchor), start_cell);
}
#endif

NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result
nalloc_medium_prepared_deallocate_checked(const nalloc_medium_runtime *runtime,
                                          nalloc_owner_domain *current_owner,
                                          uintptr_t address);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_medium_prepared_usable_size(const nalloc_medium_runtime *runtime,
                                   uintptr_t address, size_t *usable_size);

/* Cold abandoned-owner composition drains and classifies every prepared span
 * in the bounded owner arena. A live or in-flight remote return sets has_live;
 * an all-empty domain leaves it false. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result
nalloc_medium_reconcile_abandoned(const nalloc_medium_runtime *runtime,
                                  nalloc_owner_domain *owner, bool *has_live);

/* Quiescent stable-owner variant used by explicit thread close. It may clear
 * the exact active ticket immediately before retiring an empty group. */
NALLOC_NOINLINE NALLOC_COLD nalloc_medium_result nalloc_medium_reconcile_owner(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner,
    nalloc_unit_slab_active *active, bool *has_live);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
