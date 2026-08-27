#ifndef NALLOC_INTERNAL_SLAB_H
#define NALLOC_INTERNAL_SLAB_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/size_class.h"
#include "nalloc/internal/slab_plane.h"
#include "nalloc/internal/unit_slab.h"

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
  uint16_t live;
} nalloc_slab_snapshot;

/* Owner-local prepared return route. The payload base is arithmetic identity,
 * not payload metadata; local points into the separate owner-local shadow.
 * The lane is valid only for the owner epoch that prepared it. */
typedef struct {
  uintptr_t payload_base;
  nalloc_local_bitmap *local;
  uint32_t reciprocal;
  uint16_t slab_pages;
  uint8_t slot_shift;
  uint8_t reserved;
} nalloc_slab_return_lane;

#define NALLOC_SLAB_RETURN_LANE_RECIPROCAL_SHIFT UINT8_MAX

typedef uint8_t nalloc_slab_probe_outcome;

#define NALLOC_SLAB_PROBE_NOT_TARGET UINT8_C(0)
#define NALLOC_SLAB_PROBE_READY UINT8_C(1)
#define NALLOC_SLAB_PROBE_INVALID UINT8_C(2)
#define NALLOC_SLAB_PROBE_OTHER_ALLOCATION UINT8_C(3)

#if defined(__cplusplus)
static_assert(sizeof(nalloc_slab_result) == 2U);
static_assert(sizeof(nalloc_slab_local_return) == 8U);
static_assert(sizeof(nalloc_slab_snapshot) == 12U);
static_assert(sizeof(nalloc_slab_return_lane) == sizeof(uintptr_t) * 2U + 8U);
#else
_Static_assert(sizeof(nalloc_slab_result) == 2U,
               "slab slow-path results remain compact");
_Static_assert(sizeof(nalloc_slab_local_return) == 8U,
               "local return routing remains compact");
_Static_assert(sizeof(nalloc_slab_snapshot) == 12U,
               "cold slab snapshots contain no pointers");
_Static_assert(sizeof(nalloc_slab_return_lane) == sizeof(uintptr_t) * 2U + 8U,
               "prepared return lane contains two addresses and two words");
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

static inline nalloc_remote_bitmap *
nalloc_slab_remote_record_unchecked(const nalloc_geometry_layout *layout,
                                    nalloc_page_id anchor) {
  const uintptr_t address =
      layout->bases[NALLOC_GEOMETRY_REGION_REMOTE] +
      (uintptr_t)anchor.value * (uintptr_t)NALLOC_GEOMETRY_REMOTE_RECORD_BYTES;
  // Descriptor publication proves this external record page accessible.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_remote_bitmap *)address;
}

static inline nalloc_slot_id
nalloc_slab_slot_unchecked(const nalloc_geometry_layout *layout,
                           nalloc_class_id size_class, nalloc_page_id anchor,
                           uintptr_t address) {
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  const uintptr_t slab_base =
      nalloc_geometry_page_address_unchecked(&layout->geometry, anchor);
  const uint32_t offset = (uint32_t)(address - slab_base);
  return nalloc_slot_id_make(
      (uint16_t)nalloc_size_class_slot_from_offset(record, offset));
}

static inline void
nalloc_slab_return_lane_initialize(nalloc_slab_return_lane *lane) {
  lane->payload_base = 0U;
  lane->local = NULL;
  lane->reciprocal = 0U;
  lane->slab_pages = 0U;
  lane->slot_shift = 0U;
  lane->reserved = 0U;
}

/* Refill/dispatch has established a published owner-local slab. Preparation
 * performs no payload access and remains valid until the caller ends the owner
 * epoch or prepares a different slab. */
static inline void nalloc_slab_return_lane_prepare_unchecked(
    nalloc_slab_return_lane *lane, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor) {
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  lane->payload_base =
      nalloc_geometry_page_address_unchecked(&layout->geometry, anchor);
  lane->local = nalloc_slab_local_record_unchecked(layout, anchor);
  lane->reciprocal = record->reciprocal;
  lane->slab_pages = record->slab_pages;
  const uint32_t class_size = nalloc_size_class_size(record);
  lane->slot_shift = nalloc_size_is_power_of_two(class_size)
                         ? (uint8_t)nalloc_u64_trailing_zeroes(class_size)
                         : NALLOC_SLAB_RETURN_LANE_RECIPROCAL_SHIFT;
  lane->reserved = 0U;
}

static inline bool
nalloc_slab_return_lane_contains(const nalloc_slab_return_lane *lane,
                                 uintptr_t address) {
  const uintptr_t slab_bytes = (uintptr_t)lane->slab_pages
                               << NALLOC_SIZE_CLASS_PAGE_SHIFT;
  return address - lane->payload_base < slab_bytes;
}

/* Valid exact live object contract. A range hit consumes only prepared
 * owner-local state; a miss changes nothing and requires general routing. */
static inline bool
nalloc_slab_return_lane_try_unchecked(const nalloc_slab_return_lane *lane,
                                      uintptr_t address) {
  const uintptr_t wide_offset = address - lane->payload_base;
  const uintptr_t slab_bytes = (uintptr_t)lane->slab_pages
                               << NALLOC_SIZE_CLASS_PAGE_SHIFT;
  if (wide_offset >= slab_bytes) {
    return false;
  }
  const uint32_t offset = (uint32_t)wide_offset;
  uint32_t quotient = 0U;
  if (NALLOC_LIKELY(lane->slot_shift !=
                    NALLOC_SLAB_RETURN_LANE_RECIPROCAL_SHIFT)) {
    quotient = offset >> lane->slot_shift;
  } else {
    quotient =
        (uint32_t)(((uint64_t)offset * (uint64_t)lane->reciprocal) >> 32U);
  }
  const nalloc_slot_id slot = nalloc_slot_id_make((uint16_t)quotient);
  nalloc_local_bitmap_return(lane->local, slot);
  return true;
}

/* Common owner-only paths. The caller has already validated the descriptor,
 * class, anchor, exact object start, and owner token. Neither helper touches
 * payload bytes or shared metadata. */
static inline bool nalloc_slab_allocate_local_prepared_unchecked(
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id anchor, uintptr_t *address) {
  nalloc_local_bitmap *const local =
      nalloc_slab_local_record_unchecked(layout, anchor);
  nalloc_slot_id slot;
  if (!nalloc_unit_slab_consume_fixed_unchecked(local, &slot)) {
    return false;
  }
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  *address = nalloc_geometry_page_address_unchecked(&layout->geometry, anchor) +
             (uintptr_t)slot.value * (uintptr_t)nalloc_size_class_size(record);
  return true;
}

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

/* Prepared exhaustion with known backing-bitmap availability. This skips the
 * already-failed prepared probe and publishes the next bounded slot batch. */
static inline bool nalloc_slab_allocate_local_transition_unchecked(
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id anchor, uintptr_t *address) {
  nalloc_slot_id slot;
  if (!nalloc_local_bitmap_allocate_transition(
          nalloc_slab_local_record_unchecked(layout, anchor), &slot)) {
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
  const nalloc_slot_id slot =
      nalloc_slab_slot_unchecked(layout, size_class, anchor, address);
  nalloc_unit_slab_return_fixed_local_unchecked(
      nalloc_slab_local_record_unchecked(layout, anchor), slot);
}

#if !defined(__cplusplus)
/* Valid live cross-owner object contract. This touches only the isolated remote
 * record and performs one release RMW. */
static inline void
nalloc_slab_return_remote_unchecked(const nalloc_geometry_layout *layout,
                                    nalloc_class_id size_class,
                                    nalloc_page_id anchor, uintptr_t address) {
  nalloc_unit_slab_return_fixed_remote_unchecked_inline(
      nalloc_slab_remote_record_unchecked(layout, anchor),
      nalloc_slab_slot_unchecked(layout, size_class, anchor, address));
}
#endif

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
/* Exact object-base validation within a published slab and class-stride
 * lookup. The caller supplies a live allocation synchronized with deallocation;
 * this reads external descriptor/class metadata only. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_usable_size_checked(const nalloc_geometry_layout *layout,
                                uintptr_t address, size_t *usable_size);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_slab_return_local_routed_checked(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    uintptr_t address, nalloc_slab_local_return *returned);

/* Checked cross-owner routing validates the immutable descriptor and exact
 * object start without reading owner-local state or payload. Duplicate
 * detection is exact until the owner drains the remote word. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_return_remote_checked(const nalloc_geometry_layout *layout,
                                  nalloc_owner_token current_owner,
                                  uintptr_t address);

/* The owner alone drains a known slab. An overlap reports corruption after the
 * returned words have been conservatively merged into owner-local state. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_slab_drain_remote_checked(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    nalloc_class_id size_class, nalloc_page_id anchor,
    nalloc_bitmap_drain_result *result);

/* Retirement requires every local bit and no pending remote bit. A live legal
 * remote return is represented in exactly one of those planes across drain, so
 * an empty slab cannot retire around it. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_retire_empty(nalloc_page_arena *arena,
                         const nalloc_geometry_layout *layout,
                         nalloc_class_id size_class, nalloc_page_id anchor);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
