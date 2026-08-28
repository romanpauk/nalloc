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

typedef struct {
  nalloc_large_head_record *head;
  nalloc_large_head_stamp stamp;
  nalloc_large_head_physical physical;
  bool releasable;
} nalloc_large_prepared_cell;

static nalloc_large_result nalloc_large_prepare_retained_cell(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_zone_id zone, nalloc_page_id anchor, uint32_t page_count,
    bool leave_initializing, nalloc_large_prepared_cell *cell) {
  const size_t span_bytes =
      (size_t)page_count * (size_t)NALLOC_LARGE_ZONE_PAGE_BYTES;
  nalloc_large_head_record *head = NULL;
  nalloc_metadata_transaction_result prepared = nalloc_large_plane_prepare(
      runtime->layout, anchor, owner, runtime->backend, &head);
  if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    if (cell != NULL) {
      cell->releasable =
          prepared.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
          prepared.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE;
    }
    return nalloc_large_metadata_result(prepared);
  }
  prepared = nalloc_large_descriptor_prepare(runtime->layout, runtime->backend,
                                             owner, anchor, page_count);
  if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    if (cell != NULL) {
      cell->releasable =
          prepared.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
          prepared.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE;
    }
    return nalloc_large_metadata_result(prepared);
  }

  nalloc_large_head_physical prior = {0};
  nalloc_large_head_stamp stamp = {0};
  const nalloc_large_head_result begun =
      nalloc_large_head_begin_activate(head, zone, &prior, &stamp);
  if (begun != NALLOC_LARGE_HEAD_OK) {
    if (cell != NULL) {
      cell->releasable = begun == NALLOC_LARGE_HEAD_STATE_MISMATCH;
    }
    return nalloc_large_result_make(begun == NALLOC_LARGE_HEAD_STATE_MISMATCH
                                        ? NALLOC_LARGE_UNAVAILABLE
                                        : NALLOC_LARGE_QUARANTINED,
                                    NALLOC_VM_OK);
  }
  if (!nalloc_large_descriptor_free_prefix_checked(
          runtime->layout, anchor, page_count, prior.committed_pages)) {
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    if (cell != NULL) {
      cell->releasable = false;
    }
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }

  if (prior.committed_pages < page_count) {
    uintptr_t suffix = 0U;
    size_t suffix_bytes = 0U;
    if (!nalloc_large_payload_suffix(runtime, anchor, prior.committed_pages,
                                     page_count, &suffix, &suffix_bytes)) {
      (void)nalloc_large_head_quarantine(head, stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      if (cell != NULL) {
        cell->releasable = false;
      }
      return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED,
                                      NALLOC_VM_INVALID_ARGUMENT);
    }
    const nalloc_vm_status committed =
        nalloc_vm_commit(runtime->backend, suffix, suffix_bytes);
    if (committed != NALLOC_VM_OK) {
      (void)nalloc_large_descriptor_quarantine_checked(runtime->layout, anchor,
                                                       page_count);
      (void)nalloc_large_head_quarantine(head, stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      if (cell != NULL) {
        cell->releasable = false;
      }
      return nalloc_large_result_make(NALLOC_LARGE_FAILED, committed);
    }
  }
  if (!nalloc_large_descriptor_mark_retained_checked(runtime->layout, anchor,
                                                     page_count)) {
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    if (cell != NULL) {
      cell->releasable = false;
    }
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  const uintptr_t payload = nalloc_geometry_page_address_unchecked(
      &runtime->layout->geometry, anchor);
  const uint8_t flags =
      (uint8_t)(NALLOC_LARGE_HEAD_FLAG_COMMITTED |
                (prior.committed_pages == 0U ? NALLOC_LARGE_HEAD_FLAG_ZEROED
                                             : 0U) |
                nalloc_large_advise_payload(
                    runtime, payload, span_bytes, prior.flags,
                    prior.committed_pages < page_count));
  const nalloc_large_head_physical physical = {
      .committed_pages = prior.committed_pages > page_count
                             ? prior.committed_pages
                             : page_count,
      .numa_node = 0U,
      .flags = flags,
      .reserved = 0U,
  };
  if (!leave_initializing &&
      nalloc_large_head_abort_activate(head, stamp, physical) !=
          NALLOC_LARGE_HEAD_OK) {
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    if (cell != NULL) {
      cell->releasable = false;
    }
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  if (cell != NULL) {
    *cell = (nalloc_large_prepared_cell){
        .head = head,
        .stamp = stamp,
        .physical = physical,
        .releasable = !leave_initializing,
    };
  }
  return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
}

static bool
nalloc_large_group_extent_is_available(const nalloc_large_zone_snapshot *group,
                                       uint16_t extent) {
  return (group->available_words[extent / UINT16_C(64)] &
          (UINT64_C(1) << (extent % UINT16_C(64)))) != 0U;
}

static nalloc_large_container_policy *
nalloc_large_container_policy_unchecked(const nalloc_large_runtime *runtime,
                                        nalloc_page_id container) {
  const uintptr_t address =
      runtime->layout->bases[NALLOC_GEOMETRY_REGION_LOCAL] +
      (uintptr_t)(container.value + UINT32_C(2)) *
          NALLOC_GEOMETRY_LOCAL_RECORD_BYTES;
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_large_container_policy *)address;
}

static nalloc_page_id
nalloc_large_segment_control_unchecked(nalloc_page_id container,
                                       uint16_t segment) {
  return nalloc_page_id_make(container.value +
                             ((uint32_t)segment << NALLOC_CHUNK_PAGE_SHIFT) +
                             UINT32_C(1));
}

static uint16_t nalloc_large_container_segment_count(uint32_t page_count) {
  return (uint16_t)((page_count + NALLOC_CHUNK_PAGES - UINT32_C(1)) >>
                    NALLOC_CHUNK_PAGE_SHIFT);
}

// Compact page/count parameters retain the lifecycle vocabulary at each call.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static uint16_t nalloc_large_container_segment_pages(uint32_t container_pages,
                                                     uint16_t segment) {
  const uint32_t consumed = (uint32_t)segment << NALLOC_CHUNK_PAGE_SHIFT;
  const uint32_t remaining = container_pages - consumed;
  return remaining < NALLOC_CHUNK_PAGES ? (uint16_t)remaining
                                        : (uint16_t)NALLOC_CHUNK_PAGES;
}

bool nalloc_large_run_active_initialize(nalloc_large_run_active *active) {
  if (active == NULL) {
    return false;
  }
  *active = (nalloc_large_run_active){0};
  return true;
}

static bool nalloc_large_container_marker_read(
    const nalloc_large_runtime *runtime, nalloc_page_id container,
    nalloc_large_head_record **head, nalloc_large_head_snapshot *snapshot,
    nalloc_large_head_prepared_fields *fields,
    nalloc_large_partition_route *partition) {
  return head != NULL && snapshot != NULL && fields != NULL &&
         partition != NULL &&
         nalloc_large_partition_classify_checked(
             runtime->layout->geometry.profile,
             nalloc_geometry_chunk_id_unchecked(container),
             partition) == NALLOC_LARGE_PARTITION_CHUNK_LARGE &&
         partition->chunk_offset == 0U &&
         nalloc_large_plane_resolve(runtime->layout, container, head) &&
         nalloc_large_head_snapshot_read(*head, snapshot) &&
         snapshot->state == NALLOC_LARGE_HEAD_PREPARED &&
         nalloc_large_head_prepared_fields_read(*head, *snapshot, fields) &&
         fields->zone.value == partition->zone.value;
}

bool nalloc_large_run_active_is_canonical(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    const nalloc_large_run_active *active) {
  if (!nalloc_large_runtime_is_canonical(runtime) || active == NULL ||
      !nalloc_owner_token_is_valid(owner) ||
      active->live_count > NALLOC_PREPARED_RUN_PAGE_COUNT_MAX) {
    return false;
  }
  if (nalloc_active_ref_is_exhausted(active->container)) {
    return active->run.remaining_pages == 0U && active->live_count == 0U;
  }
  const nalloc_page_id container =
      nalloc_active_ref_page_unchecked(active->container);
  nalloc_large_head_record *head = NULL;
  nalloc_large_head_snapshot snapshot;
  nalloc_large_head_prepared_fields fields;
  nalloc_large_partition_route partition;
  if (!nalloc_large_container_marker_read(runtime, container, &head, &snapshot,
                                          &fields, &partition) ||
      !nalloc_owner_token_equal(fields.owner, owner)) {
    return false;
  }
  const nalloc_large_zone_record *const zone =
      nalloc_large_zone_record_for(fields.zone);
  const uint32_t container_pages = zone->usable_pages;
  const uint32_t offset = active->run.next_page.value - container.value;
  const nalloc_large_container_policy *const policy =
      nalloc_large_container_policy_unchecked(runtime, container);
  (void)head;
  return policy->generation == snapshot.generation && policy->linked == 0U &&
         offset <= container_pages &&
         active->run.remaining_pages <= container_pages - offset &&
         active->live_count <= container_pages;
}

static bool nalloc_large_restore_segments(const nalloc_large_runtime *runtime,
                                          nalloc_page_id container,
                                          uint32_t container_pages,
                                          uint16_t published_count) {
  bool restored = true;
  for (uint16_t segment = 0U; segment < published_count; ++segment) {
    nalloc_unit_slab_plane_records records;
    restored = nalloc_unit_slab_plane_resolve(
                   runtime->layout,
                   nalloc_large_segment_control_unchecked(container, segment),
                   &records) &&
               nalloc_unit_slab_plane_restore(records) && restored;
  }
  (void)container_pages;
  return restored;
}

static nalloc_large_result nalloc_large_prepare_variable_container(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_run_active *active, uint32_t requested_pages, size_t size,
    size_t alignment) {
  size_t target = size < NALLOC_LARGE_PREPARED_BYTES_MAX
                      ? NALLOC_LARGE_PREPARED_BYTES_MAX
                      : size;
  nalloc_large_zone_id zone = nalloc_large_zone_id_invalid();
  if (!nalloc_large_zone_map_checked(target, alignment, &zone)) {
    return nalloc_large_result_make(NALLOC_LARGE_UNSUPPORTED_SIZE,
                                    NALLOC_VM_OK);
  }
  const nalloc_large_zone_record *const zone_record =
      nalloc_large_zone_record_for(zone);
  const uint32_t container_pages = zone_record->usable_pages;
  if (requested_pages > container_pages) {
    return nalloc_large_result_make(NALLOC_LARGE_UNSUPPORTED_SIZE,
                                    NALLOC_VM_OK);
  }

  uint16_t group_count = 0U;
  if (!nalloc_large_partition_group_count_checked(
          runtime->layout->geometry.profile, zone, &group_count) ||
      group_count == 0U) {
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  const uint32_t mixed = owner.value ^ (owner.value >> UINT32_C(16));
  const nalloc_large_group_id start_group =
      nalloc_large_group_id_make((uint16_t)(owner.value % group_count));
  const nalloc_extent_id start_extent = nalloc_extent_id_make(
      (uint16_t)(mixed % NALLOC_LARGE_ZONE_GROUP_CAPACITY));
  nalloc_large_group_id group = nalloc_large_group_id_invalid();
  nalloc_extent_id extent = nalloc_extent_id_invalid();
  nalloc_page_id container = nalloc_page_id_invalid();
  if (!nalloc_large_pool_try_claim(runtime->pool, zone, start_group,
                                   start_extent, &group, &extent, &container)) {
    return nalloc_large_result_make(NALLOC_LARGE_UNAVAILABLE, NALLOC_VM_OK);
  }
  (void)extent;

  nalloc_large_prepared_cell prepared = {0};
  nalloc_large_result result = nalloc_large_prepare_retained_cell(
      runtime, owner, zone, container, container_pages, true, &prepared);
  if (result.outcome != NALLOC_LARGE_OK) {
    return prepared.releasable ? nalloc_large_release_claim(
                                     runtime, zone, group, container, result)
                               : result;
  }

  const uint16_t segment_count =
      nalloc_large_container_segment_count(container_pages);
  uint16_t published = 0U;
  for (uint16_t segment = 0U; segment < segment_count; ++segment) {
    const nalloc_page_id control =
        nalloc_large_segment_control_unchecked(container, segment);
    nalloc_unit_slab_plane_records records;
    const nalloc_metadata_transaction_result metadata =
        nalloc_unit_slab_plane_prepare(runtime->layout, runtime->backend,
                                       control, owner, &records);
    if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY ||
        !nalloc_unit_slab_plane_publish(
            &runtime->layout->geometry, control, owner,
            prepared.stamp.generation,
            nalloc_large_container_segment_pages(container_pages, segment),
            NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED, records)) {
      const bool restored = nalloc_large_restore_segments(
          runtime, container, container_pages, published);
      if (restored && nalloc_large_head_abort_activate(
                          prepared.head, prepared.stamp, prepared.physical) ==
                          NALLOC_LARGE_HEAD_OK) {
        result = metadata.outcome == NALLOC_METADATA_TRANSACTION_READY
                     ? nalloc_large_result_make(NALLOC_LARGE_QUARANTINED,
                                                NALLOC_VM_OK)
                     : nalloc_large_metadata_result(metadata);
        return nalloc_large_release_claim(runtime, zone, group, container,
                                          result);
      }
      (void)nalloc_large_head_quarantine(prepared.head, prepared.stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED,
                                      metadata.operation_status);
    }
    ++published;
  }

  nalloc_large_container_policy *const policy =
      nalloc_large_container_policy_unchecked(runtime, container);
  *policy = (nalloc_large_container_policy){0};
  policy->generation = prepared.stamp.generation;
  const nalloc_large_head_prepared_fields marker = {
      .owner = owner,
      .control = nalloc_large_segment_control_unchecked(container, 0U),
      .committed_pages = prepared.physical.committed_pages,
      .numa_node = prepared.physical.numa_node,
      .zone = zone,
      .flags = prepared.physical.flags,
  };
  if (nalloc_large_head_publish_prepared(prepared.head, prepared.stamp,
                                         marker) != NALLOC_LARGE_HEAD_OK) {
    (void)nalloc_large_restore_segments(runtime, container, container_pages,
                                        published);
    *policy = (nalloc_large_container_policy){0};
    (void)nalloc_large_head_quarantine(prepared.head, prepared.stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }

  active->run = (nalloc_prepared_run){container, container_pages};
  active->container = nalloc_active_ref_from_page(container);
  active->live_count = 0U;
  return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
}

static bool
nalloc_large_deactivate_current(nalloc_large_run_active *active,
                                nalloc_large_container_policy *policy) {
  if (nalloc_active_ref_is_exhausted(active->container) || policy == NULL ||
      policy->linked != 0U) {
    return false;
  }
  policy->run = active->run;
  policy->live_count = active->live_count;
  policy->next_candidate = active->candidate_head;
  policy->linked = UINT8_C(1);
  active->candidate_head = active->container;
  active->run = (nalloc_prepared_run){0};
  active->container = nalloc_active_ref_exhausted();
  active->live_count = 0U;
  return true;
}

static nalloc_large_result
nalloc_large_drain_container(const nalloc_large_runtime *runtime,
                             nalloc_owner_token owner, nalloc_page_id container,
                             nalloc_large_container_policy *policy,
                             nalloc_large_head_record **marker_head,
                             nalloc_large_head_snapshot *marker_snapshot,
                             nalloc_large_head_prepared_fields *marker_fields,
                             nalloc_large_partition_route *partition) {
  if (!nalloc_large_container_marker_read(runtime, container, marker_head,
                                          marker_snapshot, marker_fields,
                                          partition) ||
      !nalloc_owner_token_equal(marker_fields->owner, owner) ||
      policy == NULL || policy->generation != marker_snapshot->generation) {
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  const uint32_t container_pages =
      nalloc_large_zone_record_for(marker_fields->zone)->usable_pages;
  const uint16_t segment_count =
      nalloc_large_container_segment_count(container_pages);
  uint32_t returned_count = 0U;
  for (uint16_t segment = 0U; segment < segment_count; ++segment) {
    const nalloc_page_id segment_first = nalloc_page_id_make(
        container.value + ((uint32_t)segment << NALLOC_CHUNK_PAGE_SHIFT));
    const uint16_t segment_pages =
        nalloc_large_container_segment_pages(container_pages, segment);
    const nalloc_unit_slab_plane_records records =
        nalloc_unit_slab_plane_records_unchecked(
            runtime->layout,
            nalloc_large_segment_control_unchecked(container, segment));
    uint64_t returned_words[NALLOC_UNIT_SLAB_WORDS];
    nalloc_unit_slab_drain_summary summary;
    if (!nalloc_owner_token_equal(records.head->owner, owner) ||
        records.head->generation != marker_snapshot->generation ||
        records.head->cell_count != segment_pages ||
        !nalloc_unit_slab_drain_checked(records.local, records.remote,
                                        segment_pages, returned_words,
                                        &summary) ||
        summary.overlap || summary.out_of_shape) {
      return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
    }
    for (uint8_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
      uint64_t starts = returned_words[word];
      while (starts != 0U) {
        const uint16_t cell =
            (uint16_t)((uint16_t)word * UINT16_C(64) +
                       (uint16_t)nalloc_u64_trailing_zeroes(starts));
        const nalloc_page_id first =
            nalloc_page_id_make(segment_first.value + cell);
        const nalloc_page_descriptor descriptor =
            *nalloc_prepared_run_descriptor_record_unchecked(runtime->layout,
                                                             first);
        const uint32_t count =
            nalloc_page_descriptor_prepared_run_page_count(descriptor);
        if (!nalloc_prepared_run_descriptor_is_valid(runtime->layout, first,
                                                     descriptor) ||
            first.value < container.value ||
            count > container_pages - (first.value - container.value)) {
          return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED,
                                          NALLOC_VM_OK);
        }
        nalloc_prepared_run_descriptor_retire_unchecked(runtime->layout, first);
        ++returned_count;
        starts &= starts - UINT64_C(1);
      }
    }
  }
  if (returned_count > policy->live_count) {
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  policy->live_count -= returned_count;
  return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
}

static nalloc_large_result nalloc_large_retire_variable_container(
    const nalloc_large_runtime *runtime, nalloc_page_id container,
    nalloc_large_container_policy *policy,
    nalloc_large_head_record *marker_head,
    nalloc_large_head_snapshot marker_snapshot,
    nalloc_large_head_prepared_fields marker,
    nalloc_large_partition_route partition) {
  if (policy->live_count != 0U) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_large_head_prepared_fields retiring;
  nalloc_large_head_stamp stamp;
  if (marker_snapshot.state != NALLOC_LARGE_HEAD_PREPARED ||
      nalloc_large_head_begin_retire_prepared(marker_head, &retiring, &stamp) !=
          NALLOC_LARGE_HEAD_OK ||
      retiring.control.value != marker.control.value ||
      retiring.zone.value != partition.zone.value) {
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  const uint32_t container_pages =
      nalloc_large_zone_record_for(marker.zone)->usable_pages;
  const uint16_t segment_count =
      nalloc_large_container_segment_count(container_pages);
  if (!nalloc_large_restore_segments(runtime, container, container_pages,
                                     segment_count)) {
    (void)nalloc_large_head_quarantine(marker_head, stamp,
                                       NALLOC_LARGE_HEAD_RETIRING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  const nalloc_large_head_physical physical = {
      .committed_pages = retiring.committed_pages,
      .numa_node = retiring.numa_node,
      .flags =
          (uint8_t)(retiring.flags & (NALLOC_LARGE_HEAD_FLAG_COMMITTED |
                                      NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED)),
      .reserved = 0U,
  };
  if (nalloc_large_head_finish_retire(marker_head, stamp, physical) !=
      NALLOC_LARGE_HEAD_OK) {
    (void)nalloc_large_head_quarantine(marker_head, stamp,
                                       NALLOC_LARGE_HEAD_RETIRING);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  if (!nalloc_large_pool_release_extent_checked(runtime->pool, partition.zone,
                                                partition.group, container)) {
    (void)nalloc_large_head_quarantine(marker_head, stamp,
                                       NALLOC_LARGE_HEAD_AVAILABLE);
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  *policy = (nalloc_large_container_policy){0};
  return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
}

static bool
nalloc_large_candidate_can_fit(const nalloc_large_runtime *runtime,
                               const nalloc_large_container_policy *policy,
                               uint32_t page_count, size_t alignment) {
  if (policy->run.remaining_pages < page_count) {
    return false;
  }
  const uintptr_t next = nalloc_geometry_page_address_unchecked(
      &runtime->layout->geometry, policy->run.next_page);
  if (alignment <= NALLOC_LARGE_ZONE_PAGE_BYTES) {
    return true;
  }
  const uintptr_t mask = (uintptr_t)alignment - (uintptr_t)1U;
  const uintptr_t skip_bytes = ((uintptr_t)0U - next) & mask;
  const uint32_t skipped =
      (uint32_t)(skip_bytes >> runtime->layout->geometry.page_shift);
  return skipped <= policy->run.remaining_pages &&
         page_count <= policy->run.remaining_pages - skipped;
}

static void
nalloc_large_relink_candidate(nalloc_large_run_active *active,
                              nalloc_active_ref container,
                              nalloc_large_container_policy *policy) {
  policy->next_candidate = active->candidate_head;
  policy->linked = UINT8_C(1);
  active->candidate_head = container;
}

nalloc_large_result nalloc_large_run_allocate_transition(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_run_active *active, uint32_t page_count, size_t size,
    size_t alignment, uintptr_t *address) {
  uint32_t checked_pages = 0U;
  size_t span_bytes = 0U;
  if (!nalloc_large_runtime_is_canonical(runtime) || active == NULL ||
      address == NULL || !nalloc_owner_token_is_valid(owner) ||
      !nalloc_size_is_power_of_two(alignment) ||
      !nalloc_large_request_pages(size, &checked_pages, &span_bytes) ||
      checked_pages != page_count) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  (void)span_bytes;

  if (!nalloc_active_ref_is_exhausted(active->container)) {
    const nalloc_page_id container =
        nalloc_active_ref_page_unchecked(active->container);
    nalloc_large_container_policy *const policy =
        nalloc_large_container_policy_unchecked(runtime, container);
    if (!nalloc_large_deactivate_current(active, policy)) {
      return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
    }
  }

  nalloc_active_ref skipped[NALLOC_LARGE_CANDIDATE_SCAN_BUDGET] = {{0U}};
  uint8_t skipped_count = 0U;
  for (uint8_t attempt = 0U;
       attempt < NALLOC_LARGE_CANDIDATE_SCAN_BUDGET &&
       !nalloc_active_ref_is_exhausted(active->candidate_head);
       ++attempt) {
    const nalloc_active_ref reference = active->candidate_head;
    const nalloc_page_id container =
        nalloc_active_ref_page_unchecked(reference);
    nalloc_large_container_policy *const policy =
        nalloc_large_container_policy_unchecked(runtime, container);
    if (policy->linked != UINT8_C(1)) {
      return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
    }
    active->candidate_head = policy->next_candidate;
    policy->next_candidate = nalloc_active_ref_exhausted();
    policy->linked = 0U;

    nalloc_large_head_record *marker_head = NULL;
    nalloc_large_head_snapshot marker_snapshot;
    nalloc_large_head_prepared_fields marker;
    nalloc_large_partition_route partition;
    nalloc_large_result drained = nalloc_large_drain_container(
        runtime, owner, container, policy, &marker_head, &marker_snapshot,
        &marker, &partition);
    if (drained.outcome != NALLOC_LARGE_OK) {
      return drained;
    }
    const uint32_t container_pages =
        nalloc_large_zone_record_for(marker.zone)->usable_pages;
    if (policy->live_count == 0U) {
      policy->run = (nalloc_prepared_run){container, container_pages};
    }
    if (nalloc_large_candidate_can_fit(runtime, policy, page_count,
                                       alignment)) {
      active->run = policy->run;
      active->container = reference;
      active->live_count = policy->live_count;
      for (uint8_t index = 0U; index < skipped_count; ++index) {
        const nalloc_page_id skipped_container =
            nalloc_active_ref_page_unchecked(skipped[index]);
        nalloc_large_relink_candidate(active, skipped[index],
                                      nalloc_large_container_policy_unchecked(
                                          runtime, skipped_container));
      }
      if (!nalloc_large_run_allocate_prepared_unchecked(
              runtime, active, page_count, size, alignment, address)) {
        return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
      }
      return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
    }
    if (policy->live_count == 0U) {
      drained = nalloc_large_retire_variable_container(
          runtime, container, policy, marker_head, marker_snapshot, marker,
          partition);
      if (drained.outcome != NALLOC_LARGE_OK) {
        return drained;
      }
    } else {
      skipped[skipped_count++] = reference;
    }
  }
  for (uint8_t index = 0U; index < skipped_count; ++index) {
    const nalloc_page_id container =
        nalloc_active_ref_page_unchecked(skipped[index]);
    nalloc_large_relink_candidate(
        active, skipped[index],
        nalloc_large_container_policy_unchecked(runtime, container));
  }

  nalloc_large_result prepared = nalloc_large_prepare_variable_container(
      runtime, owner, active, page_count, size, alignment);
  if (prepared.outcome != NALLOC_LARGE_OK) {
    return prepared;
  }
  if (!nalloc_large_run_allocate_prepared_unchecked(runtime, active, page_count,
                                                    size, alignment, address)) {
    return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
  }
  return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_large_result
nalloc_large_run_deallocate_checked(const nalloc_large_runtime *runtime,
                                    nalloc_owner_token current_owner,
                                    uintptr_t address) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor;
  uintptr_t expected = 0U;
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(current_owner) ||
      !nalloc_geometry_page_id_checked(&runtime->layout->geometry, address,
                                       &page) ||
      !nalloc_geometry_page_address_checked(&runtime->layout->geometry, page,
                                            &expected) ||
      expected != address ||
      !nalloc_prepared_run_descriptor_resolve(runtime->layout, page,
                                              &descriptor)) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_large_partition_route partition;
  if (nalloc_large_partition_classify_checked(
          runtime->layout->geometry.profile,
          nalloc_geometry_chunk_id_unchecked(page),
          &partition) != NALLOC_LARGE_PARTITION_CHUNK_LARGE) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(page);
  const nalloc_page_id control = nalloc_page_id_make(
      (chunk.value << NALLOC_CHUNK_PAGE_SHIFT) + UINT32_C(1));
  nalloc_unit_slab_plane_records records;
  const uint16_t start_cell =
      nalloc_geometry_page_in_chunk_unchecked(page).value;
  if (!nalloc_unit_slab_plane_resolve(runtime->layout, control, &records) ||
      start_cell >= records.head->cell_count) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  const bool local =
      nalloc_owner_token_equal(records.head->owner, current_owner);
  const bool returned =
      local ? nalloc_unit_slab_return_local_checked(
                  records.local, records.head->cell_count, start_cell)
            : nalloc_unit_slab_return_remote_checked(
                  records.remote, records.head->cell_count, start_cell);
  return nalloc_large_result_make(
      returned ? NALLOC_LARGE_OK : NALLOC_LARGE_INVALID,
      returned ? NALLOC_VM_OK : NALLOC_VM_INVALID_ARGUMENT);
}

bool nalloc_large_run_usable_size(const nalloc_large_runtime *runtime,
                                  uintptr_t address, size_t *usable_size) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor;
  uintptr_t expected = 0U;
  nalloc_large_partition_route partition;
  size_t bytes = 0U;
  if (usable_size == NULL || !nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_geometry_page_id_checked(&runtime->layout->geometry, address,
                                       &page) ||
      !nalloc_geometry_page_address_checked(&runtime->layout->geometry, page,
                                            &expected) ||
      expected != address ||
      !nalloc_prepared_run_descriptor_resolve(runtime->layout, page,
                                              &descriptor) ||
      nalloc_large_partition_classify_checked(
          runtime->layout->geometry.profile,
          nalloc_geometry_chunk_id_unchecked(page),
          &partition) != NALLOC_LARGE_PARTITION_CHUNK_LARGE ||
      !nalloc_size_multiply_checked(
          nalloc_page_descriptor_prepared_run_page_count(descriptor),
          runtime->layout->page_size, &bytes)) {
    return false;
  }
  *usable_size = bytes;
  return true;
}

nalloc_large_result nalloc_large_run_reconcile_owner(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_run_active *active, bool *has_live) {
  nalloc_large_pool_components components;
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(owner) || active == NULL ||
      has_live == NULL ||
      !nalloc_large_pool_resolve(runtime->pool, &components)) {
    return nalloc_large_result_make(NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  if (!nalloc_active_ref_is_exhausted(active->container)) {
    const nalloc_page_id container =
        nalloc_active_ref_page_unchecked(active->container);
    if (!nalloc_large_deactivate_current(
            active,
            nalloc_large_container_policy_unchecked(runtime, container))) {
      return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
    }
  }
  active->candidate_head = nalloc_active_ref_exhausted();
  bool live = false;
  for (uint16_t group_index = 0U; group_index < components.group_count;
       ++group_index) {
    nalloc_large_zone_snapshot group;
    if (!nalloc_large_zone_group_snapshot_read(&components.groups[group_index],
                                               &group)) {
      return nalloc_large_result_make(NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK);
    }
    const uint32_t stride_pages = (uint32_t)group.stride_chunks
                                  << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t base_page = group.first_chunk.value
                               << NALLOC_CHUNK_PAGE_SHIFT;
    for (uint16_t extent = 0U; extent < group.extent_count; ++extent) {
      if (nalloc_large_group_extent_is_available(&group, extent)) {
        continue;
      }
      const nalloc_page_id container =
          nalloc_page_id_make(base_page + (uint32_t)extent * stride_pages);
      nalloc_large_head_record *marker_head = NULL;
      nalloc_large_head_snapshot marker_snapshot;
      nalloc_large_head_prepared_fields marker;
      nalloc_large_partition_route partition;
      if (!nalloc_large_container_marker_read(runtime, container, &marker_head,
                                              &marker_snapshot, &marker,
                                              &partition) ||
          !nalloc_owner_token_equal(marker.owner, owner)) {
        continue;
      }
      nalloc_large_container_policy *const policy =
          nalloc_large_container_policy_unchecked(runtime, container);
      policy->linked = 0U;
      policy->next_candidate = nalloc_active_ref_exhausted();
      nalloc_large_result result = nalloc_large_drain_container(
          runtime, owner, container, policy, &marker_head, &marker_snapshot,
          &marker, &partition);
      if (result.outcome != NALLOC_LARGE_OK) {
        return result;
      }
      if (policy->live_count == 0U) {
        result = nalloc_large_retire_variable_container(
            runtime, container, policy, marker_head, marker_snapshot, marker,
            partition);
        if (result.outcome != NALLOC_LARGE_OK) {
          return result;
        }
      } else {
        live = true;
        nalloc_large_relink_candidate(
            active, nalloc_active_ref_from_page(container), policy);
      }
    }
  }
  *has_live = live;
  return nalloc_large_result_make(NALLOC_LARGE_OK, NALLOC_VM_OK);
}
