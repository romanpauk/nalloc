#ifndef NALLOC_INTERNAL_SLAB_H
#define NALLOC_INTERNAL_SLAB_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/size_class.h"
#include "nalloc/internal/slab_plane.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_slab_outcome;

#define NALLOC_SLAB_OK UINT8_C(0)
#define NALLOC_SLAB_NO_CAPACITY UINT8_C(1)
#define NALLOC_SLAB_SKIPPED UINT8_C(2)
#define NALLOC_SLAB_RETRYABLE UINT8_C(3)
#define NALLOC_SLAB_QUARANTINED UINT8_C(4)
#define NALLOC_SLAB_FAILED UINT8_C(5)
#define NALLOC_SLAB_INVALID UINT8_C(6)

typedef struct {
  nalloc_slab_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_slab_result;

typedef struct {
  nalloc_page_id anchor;
  nalloc_class_id size_class;
  bool was_full;
  uint8_t reserved[2];
} nalloc_slab_local_return;

typedef struct {
  nalloc_page_id anchor;
  nalloc_class_id size_class;
  uint8_t reserved;
  uint16_t available;
  uint16_t remote_pending;
} nalloc_slab_snapshot;

typedef uint8_t nalloc_slab_probe_outcome;

#define NALLOC_SLAB_PROBE_NOT_TARGET UINT8_C(0)
#define NALLOC_SLAB_PROBE_READY UINT8_C(1)
#define NALLOC_SLAB_PROBE_INVALID UINT8_C(2)
#define NALLOC_SLAB_PROBE_OTHER_ALLOCATION UINT8_C(3)

#if defined(__cplusplus)
static_assert(sizeof(nalloc_slab_result) == 2U);
static_assert(sizeof(nalloc_slab_local_return) == 8U);
static_assert(sizeof(nalloc_slab_snapshot) == 12U);
#else
_Static_assert(sizeof(nalloc_slab_result) == 2U,
               "slab slow-path results remain compact");
_Static_assert(sizeof(nalloc_slab_local_return) == 8U,
               "local return routing remains compact");
_Static_assert(sizeof(nalloc_slab_snapshot) == 12U,
               "cold slab snapshots contain no pointers");
#endif

static inline nalloc_local_bitmap *
nalloc_slab_local_record_unchecked(const nalloc_geometry_layout *layout,
                                   nalloc_page_id anchor) {
  const uintptr_t address =
      layout->bases[NALLOC_GEOMETRY_REGION_LOCAL] +
      (uintptr_t)anchor.value * (uintptr_t)NALLOC_GEOMETRY_LOCAL_RECORD_BYTES;
  // Descriptor publication proves this external record page accessible.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_local_bitmap *)address;
}

/* Common owner-only paths. The caller has already validated the descriptor,
 * class, anchor, exact object start, and owner token. Neither helper touches
 * payload bytes or shared metadata. */
static inline bool nalloc_slab_allocate_local_unchecked(
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id anchor, uintptr_t *address) {
  nalloc_local_bitmap *const local =
      nalloc_slab_local_record_unchecked(layout, anchor);
  nalloc_slot_id slot;
  if (!nalloc_local_bitmap_allocate(local, &slot)) {
    return false;
  }
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  *address = nalloc_geometry_page_address_unchecked(&layout->geometry, anchor) +
             (uintptr_t)slot.value * (uintptr_t)nalloc_size_class_size(record);
  return true;
}

static inline void
nalloc_slab_return_local_unchecked(const nalloc_geometry_layout *layout,
                                   nalloc_class_id size_class,
                                   nalloc_page_id anchor, uintptr_t address) {
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  const uintptr_t slab_base =
      nalloc_geometry_page_address_unchecked(&layout->geometry, anchor);
  const uint32_t offset = (uint32_t)(address - slab_base);
  const nalloc_slot_id slot = nalloc_slot_id_make(
      (uint16_t)nalloc_size_class_slot_from_offset(record, offset));
  nalloc_local_bitmap_return(nalloc_slab_local_record_unchecked(layout, anchor),
                             slot);
}

/* Creation currently requires the generated 4-KiB page geometry. It reserves
 * logical pages from an already populated owner arena,
 * prepares both external bitmap planes, commits payload access lazily, and
 * publishes immutable descriptors last. */
NALLOC_NOINLINE NALLOC_COLD nalloc_slab_result nalloc_slab_create(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, nalloc_class_id size_class,
    uint8_t start_entry, nalloc_page_id *anchor);

NALLOC_NOINLINE NALLOC_COLD bool nalloc_slab_allocate_local_checked(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    nalloc_class_id size_class, nalloc_page_id anchor, uintptr_t *address);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_slab_local_available_checked(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    nalloc_class_id size_class, nalloc_page_id anchor, uint16_t *available);
/* Distinguishes an unrelated/interior page from corrupt metadata for an exact
 * owner/class anchor. Output changes only for READY. */
NALLOC_NOINLINE NALLOC_COLD nalloc_slab_probe_outcome
nalloc_slab_local_probe_checked(const nalloc_geometry_layout *layout,
                                nalloc_owner_token owner,
                                nalloc_class_id size_class, nalloc_page_id page,
                                uint16_t *available);
/* Class-agnostic owner scan used for bounded thread teardown. Interior slab
 * pages and unused descriptors are NOT_TARGET; other allocation regimes are
 * reported separately. Output changes only for READY. */
NALLOC_NOINLINE NALLOC_COLD nalloc_slab_probe_outcome
nalloc_slab_snapshot_checked(const nalloc_geometry_layout *layout,
                             nalloc_owner_token owner, nalloc_page_id page,
                             nalloc_slab_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_return_local_checked(const nalloc_geometry_layout *layout,
                                 nalloc_owner_token owner, uintptr_t address);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_slab_return_local_routed_checked(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    uintptr_t address, nalloc_slab_local_return *returned);

/* Phase 3 exposes no remote-free entry point. Retirement is safe only under
 * owner-local use and still verifies that the prepared remote bitmap is empty.
 * Phase 4 must add the shared slab lifecycle before concurrent remote return.
 */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_retire_empty(nalloc_page_arena *arena,
                         const nalloc_geometry_layout *layout,
                         nalloc_class_id size_class, nalloc_page_id anchor);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
