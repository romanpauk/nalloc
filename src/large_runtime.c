#include "nalloc/internal/large_runtime.h"

#include <limits.h>

#include "nalloc/internal/bits.h"
#include "nalloc/internal/large_descriptor.h"
#include "nalloc/internal/large_plane.h"

_Static_assert(NALLOC_LARGE_HEAD_FLAG_COMMITTED ==
                       NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED &&
                   NALLOC_LARGE_HEAD_FLAG_ZEROED ==
                       NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED,
               "large-head and descriptor payload flags must agree");

static nalloc_large_result
nalloc_large_result_make(nalloc_large_outcome outcome,
                         nalloc_vm_status operation_status) {
  return (nalloc_large_result){outcome, operation_status};
}

bool nalloc_large_runtime_is_canonical(const nalloc_large_runtime *runtime) {
  return runtime != NULL && runtime->layout != NULL && runtime->pool != NULL &&
         nalloc_vm_backend_is_complete(runtime->backend) &&
         nalloc_large_pool_is_ready(runtime->pool) &&
         runtime->layout->page_size == NALLOC_LARGE_ZONE_PAGE_BYTES &&
         runtime->layout->geometry.page_shift == NALLOC_LARGE_ZONE_PAGE_SHIFT &&
         runtime->layout->geometry.profile == runtime->pool->profile &&
         runtime->layout->geometry.chunk_count ==
             nalloc_large_partition_records[runtime->pool->profile]
                 .chunk_count &&
         runtime->layout->ordinary_chunk_count ==
             nalloc_large_partition_records[runtime->pool->profile]
                 .ordinary_chunk_count;
}

static nalloc_large_result
nalloc_large_metadata_result(nalloc_metadata_transaction_result result) {
  switch (result.outcome) {
  case NALLOC_METADATA_TRANSACTION_SKIPPED:
    return nalloc_large_result_make(NALLOC_LARGE_UNAVAILABLE,
                                    result.operation_status);
  case NALLOC_METADATA_TRANSACTION_RETRYABLE:
    return nalloc_large_result_make(NALLOC_LARGE_RETRYABLE,
                                    result.operation_status);
  case NALLOC_METADATA_TRANSACTION_QUARANTINED:
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED,
                                    result.operation_status);
  default:
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    result.operation_status);
  }
}

static nalloc_large_result
nalloc_large_release_claim(const nalloc_large_runtime *runtime,
                           nalloc_large_zone_id zone,
                           nalloc_large_group_id group, nalloc_page_id anchor,
                           nalloc_large_result result) {
  return nalloc_large_pool_release_extent_checked(runtime->pool, zone, group,
                                                  anchor)
             ? result
             : nalloc_large_result_make(NALLOC_LARGE_QUARANTINED,
                                        result.operation_status);
}

static bool nalloc_large_request_pages(size_t size, uint32_t *page_count,
                                       size_t *span_bytes) {
  size_t aligned = 0U;
  if (page_count == NULL || span_bytes == NULL || size == 0U ||
      size > NALLOC_LARGE_ZONE_MAX_BYTES || size > UINT32_MAX ||
      !nalloc_size_align_up_checked(size, NALLOC_LARGE_ZONE_PAGE_BYTES,
                                    &aligned) ||
      aligned / NALLOC_LARGE_ZONE_PAGE_BYTES == 0U ||
      aligned / NALLOC_LARGE_ZONE_PAGE_BYTES >
          NALLOC_LARGE_DESCRIPTOR_PAGE_COUNT_MAX) {
    return false;
  }
  *page_count = (uint32_t)(aligned / NALLOC_LARGE_ZONE_PAGE_BYTES);
  *span_bytes = aligned;
  return true;
}

static bool nalloc_large_payload_suffix(const nalloc_large_runtime *runtime,
                                        nalloc_page_id anchor,
                                        uint32_t prior_pages,
                                        uint32_t requested_pages,
                                        uintptr_t *address, size_t *bytes) {
  size_t prior_bytes = 0U;
  size_t suffix_bytes = 0U;
  const uintptr_t payload = nalloc_geometry_page_address_unchecked(
      &runtime->layout->geometry, anchor);
  return prior_pages < requested_pages && address != NULL && bytes != NULL &&
         nalloc_size_multiply_checked(
             (size_t)prior_pages, NALLOC_LARGE_ZONE_PAGE_BYTES, &prior_bytes) &&
         nalloc_size_multiply_checked((size_t)(requested_pages - prior_pages),
                                      NALLOC_LARGE_ZONE_PAGE_BYTES,
                                      &suffix_bytes) &&
         nalloc_uintptr_add_checked(payload, (uintptr_t)prior_bytes, address) &&
         (*bytes = suffix_bytes) != 0U;
}

// Advice inputs deliberately retain their address/size/compact flag types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static uint8_t nalloc_large_advise_payload(const nalloc_large_runtime *runtime,
                                           uintptr_t payload, size_t span_bytes,
                                           uint8_t prior_flags,
                                           bool prefix_grew) {
  uint8_t flags =
      prefix_grew
          ? 0U
          : (uint8_t)(prior_flags & NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED);
  nalloc_vm_region interior = {0};
  if ((flags == 0U || prefix_grew) &&
      (runtime->layout->vm_capabilities &
       (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) ==
          (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE) &&
      nalloc_vm_huge_page_range_checked(
          payload, span_bytes, runtime->layout->huge_page_size, &interior) &&
      nalloc_vm_advise_huge(runtime->backend, interior.base, interior.bytes,
                            NALLOC_VM_HUGE_PAGE_PREFER) == NALLOC_VM_OK) {
    flags = (uint8_t)(flags | NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED);
  }
  return flags;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

// Policy dimensions deliberately retain their compact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_large_result nalloc_large_allocate(const nalloc_large_runtime *runtime,
                                          nalloc_owner_token claimant,
                                          nalloc_large_group_id start_group,
                                          nalloc_extent_id start_extent,
                                          size_t size, size_t alignment,
                                          uintptr_t *address) {
  nalloc_large_zone_id zone = nalloc_large_zone_id_invalid();
  uint32_t requested_pages = 0U;
  size_t span_bytes = 0U;
  if (!nalloc_large_runtime_is_canonical(runtime) || address == NULL ||
      !nalloc_owner_token_is_valid(claimant) ||
      !nalloc_large_group_id_is_valid(start_group) ||
      !nalloc_extent_id_is_valid(start_extent)) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  if (!nalloc_large_zone_map_checked(size, alignment, &zone) ||
      !nalloc_large_request_pages(size, &requested_pages, &span_bytes)) {
    return nalloc_large_result_make(NALLOC_LARGE_UNSUPPORTED_SIZE,
                                    NALLOC_VM_OK);
  }

  nalloc_large_group_id group = nalloc_large_group_id_invalid();
  nalloc_extent_id extent = nalloc_extent_id_invalid();
  nalloc_page_id anchor = nalloc_page_id_invalid();
  if (!nalloc_large_pool_try_claim(runtime->pool, zone, start_group,
                                   start_extent, &group, &extent, &anchor)) {
    return nalloc_large_result_make(NALLOC_LARGE_UNAVAILABLE, NALLOC_VM_OK);
  }
  (void)extent;

  nalloc_large_head_record *head = NULL;
  nalloc_metadata_transaction_result prepared = nalloc_large_plane_prepare(
      runtime->layout, anchor, claimant, runtime->backend, &head);
  if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    const nalloc_large_result failure = nalloc_large_metadata_result(prepared);
    return prepared.outcome == NALLOC_METADATA_TRANSACTION_QUARANTINED ||
                   prepared.outcome == NALLOC_METADATA_TRANSACTION_INVALID
               ? failure
               : nalloc_large_release_claim(runtime, zone, group, anchor,
                                            failure);
  }
  prepared = nalloc_large_descriptor_prepare(runtime->layout, runtime->backend,
                                             claimant, anchor, requested_pages);
  if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    const nalloc_large_result failure = nalloc_large_metadata_result(prepared);
    return prepared.outcome == NALLOC_METADATA_TRANSACTION_QUARANTINED ||
                   prepared.outcome == NALLOC_METADATA_TRANSACTION_INVALID
               ? failure
               : nalloc_large_release_claim(runtime, zone, group, anchor,
                                            failure);
  }

  nalloc_large_head_physical prior = {0};
  nalloc_large_head_stamp stamp = {0};
  const nalloc_large_head_result begun =
      nalloc_large_head_begin_activate(head, zone, &prior, &stamp);
  if (begun != NALLOC_LARGE_HEAD_OK) {
    const nalloc_large_result failure = nalloc_large_result_make(
        begun == NALLOC_LARGE_HEAD_STATE_MISMATCH ? NALLOC_LARGE_UNAVAILABLE
                                                  : NALLOC_LARGE_QUARANTINED,
        NALLOC_VM_OK);
    return begun == NALLOC_LARGE_HEAD_STATE_MISMATCH
               ? nalloc_large_release_claim(runtime, zone, group, anchor,
                                            failure)
               : failure;
  }
  if (!nalloc_large_descriptor_free_prefix_checked(
          runtime->layout, anchor, requested_pages, prior.committed_pages)) {
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }

  const uintptr_t payload = nalloc_geometry_page_address_unchecked(
      &runtime->layout->geometry, anchor);
  uint32_t committed_pages = prior.committed_pages;
  if (committed_pages < requested_pages) {
    uintptr_t suffix = 0U;
    size_t suffix_bytes = 0U;
    if (!nalloc_large_payload_suffix(runtime, anchor, committed_pages,
                                     requested_pages, &suffix, &suffix_bytes)) {
      (void)nalloc_large_head_quarantine(head, stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED,
                                      NALLOC_VM_INVALID_ARGUMENT);
    }
    const nalloc_vm_status committed =
        nalloc_vm_commit(runtime->backend, suffix, suffix_bytes);
    if (committed != NALLOC_VM_OK) {
      (void)nalloc_large_descriptor_quarantine_checked(runtime->layout, anchor,
                                                       requested_pages);
      (void)nalloc_large_head_quarantine(head, stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      return nalloc_large_result_make(NALLOC_LARGE_FAILED, committed);
    }
    committed_pages = requested_pages;
  }

  const uint8_t payload_flags =
      (uint8_t)(NALLOC_LARGE_HEAD_FLAG_COMMITTED |
                (prior.committed_pages == 0U ? NALLOC_LARGE_HEAD_FLAG_ZEROED
                                             : 0U));
  const uint8_t physical_flags =
      (uint8_t)(payload_flags | nalloc_large_advise_payload(
                                    runtime, payload, span_bytes, prior.flags,
                                    requested_pages > prior.committed_pages));
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (!nalloc_page_descriptor_make_large(
          (nalloc_large_descriptor_fields){anchor, payload_flags},
          &descriptor) ||
      !nalloc_large_descriptor_publish_checked(runtime->layout, anchor,
                                               requested_pages, descriptor)) {
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }

  const nalloc_large_head_fields fields = {
      .requested_size = (uint32_t)size,
      .committed_pages = committed_pages,
      .numa_node = 0U,
      .alignment_shift = (uint8_t)nalloc_size_floor_log2(alignment),
      .zone = zone,
      .flags = physical_flags,
      .reserved = {0U, 0U, 0U},
  };
  if (nalloc_large_head_publish_live(head, stamp, fields) !=
      NALLOC_LARGE_HEAD_OK) {
    (void)nalloc_large_descriptor_retire_checked(runtime->layout, anchor,
                                                 requested_pages, descriptor);
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  *address = payload;
  return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static bool nalloc_large_live_fields_match(
    const nalloc_large_runtime *runtime, uintptr_t address,
    nalloc_page_id anchor, nalloc_large_partition_route route,
    nalloc_page_descriptor descriptor, nalloc_large_head_fields fields,
    uint32_t *requested_pages, nalloc_page_descriptor *expected) {
  size_t span_bytes = 0U;
  uintptr_t payload = 0U;
  const uint8_t descriptor_flags =
      nalloc_page_descriptor_span_flags(descriptor);
  const uint8_t payload_flags =
      (uint8_t)(fields.flags & (NALLOC_LARGE_HEAD_FLAG_COMMITTED |
                                NALLOC_LARGE_HEAD_FLAG_ZEROED));
  return requested_pages != NULL && expected != NULL &&
         route.chunk_offset == 0U && fields.zone.value == route.zone.value &&
         nalloc_large_request_pages(fields.requested_size, requested_pages,
                                    &span_bytes) &&
         fields.committed_pages >= *requested_pages &&
         descriptor_flags == payload_flags &&
         nalloc_page_descriptor_span_anchor(descriptor).value == anchor.value &&
         nalloc_geometry_page_address_checked(&runtime->layout->geometry,
                                              anchor, &payload) &&
         payload == address &&
         address % ((uintptr_t)1U << fields.alignment_shift) == 0U &&
         nalloc_page_descriptor_make_large(
             (nalloc_large_descriptor_fields){anchor, descriptor_flags},
             expected) &&
         nalloc_large_descriptor_range_is_valid(runtime->layout, anchor,
                                                *requested_pages, *expected);
}

bool nalloc_large_usable_size(const nalloc_large_runtime *runtime,
                              uintptr_t address, size_t *usable_size) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (usable_size == NULL || !nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_geometry_page_id_checked(&runtime->layout->geometry, address,
                                       &page) ||
      !nalloc_large_descriptor_resolve_live(runtime->layout, page,
                                            &descriptor)) {
    return false;
  }
  const nalloc_page_id anchor = nalloc_page_descriptor_span_anchor(descriptor);
  nalloc_large_partition_route route;
  nalloc_large_head_record *head = NULL;
  nalloc_large_head_snapshot snapshot;
  nalloc_large_head_fields fields;
  uint32_t requested_pages = 0U;
  nalloc_page_descriptor expected = nalloc_page_descriptor_unused();
  if (nalloc_large_partition_classify_checked(
          runtime->layout->geometry.profile,
          nalloc_geometry_chunk_id_unchecked(anchor),
          &route) != NALLOC_LARGE_PARTITION_CHUNK_LARGE ||
      !nalloc_large_plane_resolve(runtime->layout, anchor, &head) ||
      !nalloc_large_head_snapshot_read(head, &snapshot) ||
      !nalloc_large_head_fields_read(head, snapshot, &fields) ||
      !nalloc_large_live_fields_match(runtime, address, anchor, route,
                                      descriptor, fields, &requested_pages,
                                      &expected)) {
    return false;
  }
  *usable_size = (size_t)requested_pages * NALLOC_LARGE_ZONE_PAGE_BYTES;
  return true;
}

nalloc_large_result nalloc_large_deallocate(const nalloc_large_runtime *runtime,
                                            uintptr_t address) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_geometry_page_id_checked(&runtime->layout->geometry, address,
                                       &page) ||
      !nalloc_large_descriptor_resolve_live(runtime->layout, page,
                                            &descriptor)) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  const nalloc_page_id anchor = nalloc_page_descriptor_span_anchor(descriptor);
  nalloc_large_partition_route route;
  uintptr_t expected_address = 0U;
  if (nalloc_large_partition_classify_checked(
          runtime->layout->geometry.profile,
          nalloc_geometry_chunk_id_unchecked(anchor),
          &route) != NALLOC_LARGE_PARTITION_CHUNK_LARGE ||
      route.chunk_offset != 0U ||
      !nalloc_geometry_page_address_checked(&runtime->layout->geometry, anchor,
                                            &expected_address) ||
      expected_address != address) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }

  nalloc_large_head_record *head = NULL;
  if (!nalloc_large_plane_resolve(runtime->layout, anchor, &head)) {
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  nalloc_large_head_fields fields = {0};
  nalloc_large_head_stamp stamp = {0};
  if (nalloc_large_head_begin_retire(head, &fields, &stamp) !=
      NALLOC_LARGE_HEAD_OK) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID, NALLOC_VM_OK);
  }

  uint32_t requested_pages = 0U;
  nalloc_page_descriptor expected = nalloc_page_descriptor_unused();
  if (!nalloc_large_live_fields_match(runtime, address, anchor, route,
                                      descriptor, fields, &requested_pages,
                                      &expected) ||
      !nalloc_large_descriptor_retire_checked(runtime->layout, anchor,
                                              requested_pages, expected)) {
    (void)nalloc_large_head_quarantine(head, stamp, NALLOC_LARGE_HEAD_RETIRING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }

  if (!nalloc_large_pool_release_extent_checked(runtime->pool, route.zone,
                                                route.group, anchor)) {
    (void)nalloc_large_head_quarantine(head, stamp, NALLOC_LARGE_HEAD_RETIRING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  const nalloc_large_head_physical retained = {
      .committed_pages = fields.committed_pages,
      .numa_node = fields.numa_node,
      .flags =
          (uint8_t)(fields.flags & (NALLOC_LARGE_HEAD_FLAG_COMMITTED |
                                    NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED)),
      .reserved = 0U,
  };
  if (nalloc_large_head_finish_retire(head, stamp, retained) !=
      NALLOC_LARGE_HEAD_OK) {
    (void)nalloc_large_head_quarantine(head, stamp, NALLOC_LARGE_HEAD_RETIRING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
}
