#include "nalloc/internal/large_runtime.h"

#include <limits.h>

#include "nalloc/internal/bits.h"
#include "nalloc/internal/large_descriptor.h"
#include "nalloc/internal/large_plane.h"
#include "nalloc/internal/small_slab.h"

_Static_assert(NALLOC_LARGE_HEAD_FLAG_COMMITTED ==
                       NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED &&
                   NALLOC_LARGE_HEAD_FLAG_ZEROED ==
                       NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED,
               "large-head and descriptor payload flags must agree");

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

_Static_assert(NALLOC_METADATA_TRANSACTION_SKIPPED + UINT8_C(1) ==
                       NALLOC_LARGE_UNAVAILABLE &&
                   NALLOC_METADATA_TRANSACTION_RETRYABLE + UINT8_C(1) ==
                       NALLOC_LARGE_RETRYABLE &&
                   NALLOC_METADATA_TRANSACTION_QUARANTINED + UINT8_C(1) ==
                       NALLOC_LARGE_QUARANTINED,
               "metadata retry outcomes have a fixed large outcome offset");

static nalloc_large_result
nalloc_large_metadata_result(nalloc_metadata_transaction_result result) {
  const nalloc_large_outcome outcome =
      result.outcome == NALLOC_METADATA_TRANSACTION_READY ||
              result.outcome == NALLOC_METADATA_TRANSACTION_INVALID
          ? NALLOC_LARGE_INVALID
          : (nalloc_large_outcome)(result.outcome + UINT8_C(1));
  return (nalloc_large_result){outcome, result.operation_status};
}

static nalloc_large_result
nalloc_large_release_claim(const nalloc_large_runtime *runtime,
                           nalloc_large_zone_id zone,
                           nalloc_large_group_id group, nalloc_page_id anchor,
                           nalloc_large_result result) {
  return nalloc_large_pool_try_release_extent(runtime->pool, zone, group,
                                              anchor)
             ? result
             : (nalloc_large_result){NALLOC_LARGE_QUARANTINED,
                                     result.operation_status};
}

static bool nalloc_large_request_pages(size_t size, uint32_t *page_count,
                                       size_t *span_bytes) {
  size_t aligned = 0U;
  if (page_count == NULL || span_bytes == NULL || size == 0U ||
      size > NALLOC_LARGE_ZONE_MAX_BYTES || size > UINT32_MAX ||
      !nalloc_size_try_align_up(size, NALLOC_LARGE_ZONE_PAGE_BYTES, &aligned) ||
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
  const uintptr_t payload =
      nalloc_geometry_page_address(&runtime->layout->geometry, anchor);
  return prior_pages < requested_pages && address != NULL && bytes != NULL &&
         nalloc_size_try_multiply((size_t)prior_pages,
                                  NALLOC_LARGE_ZONE_PAGE_BYTES, &prior_bytes) &&
         nalloc_size_try_multiply((size_t)(requested_pages - prior_pages),
                                  NALLOC_LARGE_ZONE_PAGE_BYTES,
                                  &suffix_bytes) &&
         nalloc_uintptr_try_add(payload, (uintptr_t)prior_bytes, address) &&
         (*bytes = suffix_bytes) != 0U;
}

// Advice inputs deliberately retain their address/size/compact flag types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static uint8_t nalloc_large_advise_payload(const nalloc_large_runtime *runtime,
                                           uintptr_t payload, size_t span_bytes,
                                           uint8_t prior_flags,
                                           bool prefix_grew,
                                           nalloc_large_backing_policy policy) {
  nalloc_vm_region interior = {0};
  uint8_t flags =
      prefix_grew
          ? 0U
          : (uint8_t)(prior_flags & NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED);
  if (policy == NALLOC_LARGE_BACKING_AVOID_HUGE &&
      (runtime->layout->vm_capabilities &
       (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) ==
          (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE) &&
      nalloc_vm_try_huge_page_range(
          payload, span_bytes, runtime->layout->huge_page_size, &interior) &&
      nalloc_vm_advise_huge(runtime->backend, interior.base, interior.bytes,
                            NALLOC_VM_HUGE_PAGE_AVOID) == NALLOC_VM_OK) {
    return 0U;
  }
  if (policy == NALLOC_LARGE_BACKING_PREFER_HUGE &&
      (flags == 0U || prefix_grew) &&
      (runtime->layout->vm_capabilities &
       (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) ==
          (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE) &&
      nalloc_vm_try_huge_page_range(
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
} nalloc_large_activation;

static nalloc_large_result nalloc_large_activate_retained_slot(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_zone_id zone, nalloc_page_id anchor, uint32_t page_count,
    bool leave_initializing, nalloc_large_backing_policy backing_policy,
    nalloc_large_activation *slot) {
  const size_t span_bytes =
      (size_t)page_count * (size_t)NALLOC_LARGE_ZONE_PAGE_BYTES;
  nalloc_large_head_record *head = NULL;
  nalloc_metadata_transaction_result metadata = nalloc_large_plane_prepare(
      runtime->layout, anchor, owner, runtime->backend, &head);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    if (slot != NULL) {
      slot->releasable =
          metadata.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
          metadata.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE;
    }
    return nalloc_large_metadata_result(metadata);
  }
  metadata = nalloc_large_descriptor_prepare(runtime->layout, runtime->backend,
                                             owner, anchor, page_count);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    if (slot != NULL) {
      slot->releasable =
          metadata.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
          metadata.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE;
    }
    return nalloc_large_metadata_result(metadata);
  }

  nalloc_large_head_physical prior = {0};
  nalloc_large_head_stamp stamp = {0};
  const nalloc_large_head_result begun =
      nalloc_large_head_begin_activate(head, zone, &prior, &stamp);
  if (begun != NALLOC_LARGE_HEAD_OK) {
    if (slot != NULL) {
      slot->releasable = begun == NALLOC_LARGE_HEAD_STATE_MISMATCH;
    }
    return (nalloc_large_result){begun == NALLOC_LARGE_HEAD_STATE_MISMATCH
                                     ? NALLOC_LARGE_UNAVAILABLE
                                     : NALLOC_LARGE_QUARANTINED,
                                 NALLOC_VM_OK};
  }
  if (!nalloc_large_descriptor_try_free_prefix(
          runtime->layout, anchor, page_count, prior.committed_pages)) {
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    if (slot != NULL) {
      slot->releasable = false;
    }
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }

  if (prior.committed_pages < page_count) {
    uintptr_t suffix = 0U;
    size_t suffix_bytes = 0U;
    if (!nalloc_large_payload_suffix(runtime, anchor, prior.committed_pages,
                                     page_count, &suffix, &suffix_bytes)) {
      (void)nalloc_large_head_quarantine(head, stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      if (slot != NULL) {
        slot->releasable = false;
      }
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED,
                                   NALLOC_VM_INVALID_ARGUMENT};
    }
    const nalloc_vm_status committed =
        nalloc_vm_commit(runtime->backend, suffix, suffix_bytes);
    if (committed != NALLOC_VM_OK) {
      (void)nalloc_large_descriptor_try_quarantine(runtime->layout, anchor,
                                                   page_count);
      (void)nalloc_large_head_quarantine(head, stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      if (slot != NULL) {
        slot->releasable = false;
      }
      return (nalloc_large_result){NALLOC_LARGE_FAILED, committed};
    }
  }
  if (!nalloc_large_descriptor_try_mark_retained(runtime->layout, anchor,
                                                 page_count)) {
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    if (slot != NULL) {
      slot->releasable = false;
    }
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  const uintptr_t payload =
      nalloc_geometry_page_address(&runtime->layout->geometry, anchor);
  const uint8_t flags =
      (uint8_t)(NALLOC_LARGE_HEAD_FLAG_COMMITTED |
                (prior.committed_pages == 0U ? NALLOC_LARGE_HEAD_FLAG_ZEROED
                                             : 0U) |
                nalloc_large_advise_payload(
                    runtime, payload, span_bytes, prior.flags,
                    prior.committed_pages < page_count, backing_policy));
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
    if (slot != NULL) {
      slot->releasable = false;
    }
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  if (slot != NULL) {
    *slot = (nalloc_large_activation){
        .head = head,
        .stamp = stamp,
        .physical = physical,
        .releasable = !leave_initializing,
    };
  }
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

static bool
nalloc_large_group_extent_is_available(const nalloc_large_zone_snapshot *group,
                                       uint16_t extent) {
  return (group->available_words[extent / UINT16_C(64)] &
          (UINT64_C(1) << (extent % UINT16_C(64)))) != 0U;
}

static nalloc_large_container_policy *
nalloc_large_container_policy_record(const nalloc_large_runtime *runtime,
                                     nalloc_page_id container) {
  const uintptr_t address =
      runtime->layout->bases[NALLOC_GEOMETRY_REGION_LOCAL] +
      (uintptr_t)(container.value + UINT32_C(2)) *
          NALLOC_GEOMETRY_LOCAL_RECORD_BYTES;
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_large_container_policy *)address;
}

static bool nalloc_large_reuse_tail_read(const nalloc_large_runtime *runtime,
                                         const nalloc_large_active *active,
                                         nalloc_large_container_policy **tail) {
  *tail = NULL;
  if (nalloc_slab_ref_is_exhausted(active->candidate_head)) {
    return nalloc_slab_ref_is_exhausted(active->candidate_tail);
  }
  if (nalloc_slab_ref_is_exhausted(active->candidate_tail)) {
    return false;
  }
  nalloc_large_container_policy *const policy =
      nalloc_large_container_policy_record(
          runtime, nalloc_slab_ref_page(active->candidate_tail));
  if (policy->linked != UINT8_C(1) ||
      !nalloc_slab_ref_is_exhausted(policy->next_candidate)) {
    return false;
  }
  *tail = policy;
  return true;
}

static nalloc_page_id nalloc_large_segment_control(nalloc_page_id container,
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

static bool
nalloc_large_policy_is_canonical(const nalloc_large_runtime *runtime,
                                 const nalloc_large_container_policy *policy,
                                 nalloc_page_id container,
                                 uint32_t extent_pages) {
  if (policy == NULL || policy->page_count == 0U ||
      policy->page_count > extent_pages || policy->shared > UINT8_C(1) ||
      policy->slab_huge_advice_done > UINT8_C(1)) {
    return false;
  }
  if (policy->shared == 0U) {
    return extent_pages != NALLOC_PAGE_CONTAINER_PAGES;
  }
  return policy->page_count == NALLOC_PAGE_CONTAINER_PAGES &&
         nalloc_page_container_is_canonical(runtime->layout, container,
                                            policy->page_count);
}

static bool
nalloc_large_container_is_empty(const nalloc_large_runtime *runtime,
                                const nalloc_large_container_policy *policy,
                                nalloc_page_id container) {
  if (policy->shared != 0U) {
    return nalloc_page_container_is_empty(runtime->layout, container,
                                          policy->page_count);
  }
  return nalloc_page_descriptor_is_free(
      *nalloc_slot_range_descriptor_record(runtime->layout, container));
}

static bool
nalloc_large_reserve_cursor(const nalloc_large_runtime *runtime,
                            const nalloc_large_container_policy *policy,
                            nalloc_page_id container, uint32_t request_pages,
                            size_t alignment, nalloc_slab_cursor *cursor) {
  if (policy->shared == 0U) {
    if (!nalloc_large_container_is_empty(runtime, policy, container)) {
      return false;
    }
    *cursor = (nalloc_slab_cursor){
        nalloc_page_id_make(container.value + policy->page_count),
        policy->page_count};
    return true;
  }
  const uint32_t alignment_pages =
      alignment <= runtime->layout->page_size
          ? UINT32_C(1)
          : (uint32_t)(alignment / runtime->layout->page_size);
  nalloc_page_range range;
  if (!nalloc_page_container_reserve_tail(runtime->layout, container,
                                          policy->page_count, request_pages,
                                          alignment_pages, &range)) {
    return false;
  }
  *cursor = (nalloc_slab_cursor){
      nalloc_page_id_make(range.first.value + range.page_count),
      range.page_count};
  return true;
}

bool nalloc_large_active_initialize(nalloc_large_active *active) {
  if (active == NULL) {
    return false;
  }
  *active = (nalloc_large_active){0};
  return true;
}

void nalloc_large_coalesce_local_returns(const nalloc_geometry_layout *layout,
                                         nalloc_large_active *active) {
  if (layout == NULL || active == NULL ||
      nalloc_slab_ref_is_exhausted(active->container) ||
      active->local_return_count == 0U) {
    return;
  }
  const nalloc_page_id container = nalloc_slab_ref_page(active->container);
  for (uint8_t merged = 0U; merged < NALLOC_LARGE_LOCAL_COALESCE_LIMIT &&
                            active->local_return_count != 0U;
       ++merged) {
    const nalloc_page_id next = active->cursor.next_slot;
    const uint32_t offset = next.value - container.value;
    if (offset >= NALLOC_PAGE_CONTAINER_PAGES) {
      return;
    }
    const nalloc_page_id control = nalloc_page_id_make(
        (nalloc_geometry_chunk_id(next).value << NALLOC_CHUNK_PAGE_SHIFT) +
        UINT32_C(1));
    nalloc_slab_local_returns *const local =
        nalloc_slab_local_record(layout, control);
    const uint16_t slot = nalloc_geometry_page_in_chunk(next).value;
    const uint8_t word = (uint8_t)(slot / NALLOC_BITMAP_WORD_BITS);
    const uint64_t bit = UINT64_C(1) << (slot % NALLOC_BITMAP_WORD_BITS);
    const uint64_t returned = local->returned_words[word];
    if ((returned & bit) == 0U) {
      return;
    }
    const nalloc_page_descriptor descriptor =
        *nalloc_slot_range_descriptor_record(layout, next);
    const uint32_t page_count =
        nalloc_page_descriptor_slot_range_slot_count(descriptor);
    if (nalloc_page_descriptor_kind(descriptor) !=
            NALLOC_PAGE_KIND_SLOT_RANGE ||
        page_count == 0U || page_count > NALLOC_PAGE_CONTAINER_PAGES - offset ||
        page_count >
            NALLOC_PAGE_CONTAINER_PAGES - active->cursor.available_slots) {
      return;
    }
    local->returned_words[word] = returned & ~bit;
    nalloc_slot_range_descriptor_retire(layout, next);
    active->cursor.next_slot.value += page_count;
    active->cursor.available_slots += page_count;
    --active->local_return_count;
  }
}

static bool nalloc_large_container_marker_read(
    const nalloc_large_runtime *runtime, nalloc_page_id container,
    nalloc_large_head_record **head, nalloc_large_head_snapshot *snapshot,
    nalloc_large_head_owned_fields *fields,
    nalloc_large_partition_route *partition) {
  return head != NULL && snapshot != NULL && fields != NULL &&
         partition != NULL &&
         nalloc_large_partition_try_classify(
             runtime->layout->geometry.profile,
             nalloc_geometry_chunk_id(container),
             partition) == NALLOC_LARGE_PARTITION_CHUNK_LARGE &&
         partition->chunk_offset == 0U &&
         nalloc_large_plane_resolve(runtime->layout, container, head) &&
         nalloc_large_head_snapshot_read(*head, snapshot) &&
         snapshot->state == NALLOC_LARGE_HEAD_OWNED &&
         nalloc_large_head_owned_fields_read(*head, *snapshot, fields) &&
         fields->zone.value == partition->zone.value;
}

bool nalloc_large_active_is_canonical(const nalloc_large_runtime *runtime,
                                      nalloc_owner_token owner,
                                      const nalloc_large_active *active) {
  if (!nalloc_large_runtime_is_canonical(runtime) || active == NULL ||
      !nalloc_owner_token_is_valid(owner) ||
      active->local_return_count > NALLOC_PAGE_CONTAINER_PAGES ||
      nalloc_slab_ref_is_exhausted(active->candidate_head) !=
          nalloc_slab_ref_is_exhausted(active->candidate_tail)) {
    return false;
  }
  if (nalloc_slab_ref_is_exhausted(active->container)) {
    return active->cursor.available_slots == 0U &&
           active->local_return_count == 0U;
  }
  const nalloc_page_id container = nalloc_slab_ref_page(active->container);
  nalloc_large_head_record *head = NULL;
  nalloc_large_head_snapshot snapshot;
  nalloc_large_head_owned_fields fields;
  nalloc_large_partition_route partition;
  if (!nalloc_large_container_marker_read(runtime, container, &head, &snapshot,
                                          &fields, &partition) ||
      !nalloc_owner_token_equal(fields.owner, owner)) {
    return false;
  }
  const nalloc_large_zone_record *const zone =
      nalloc_large_zone_record_for(fields.zone);
  const nalloc_large_container_policy *const policy =
      nalloc_large_container_policy_record(runtime, container);
  if (active->cursor.next_slot.value < container.value ||
      !nalloc_large_policy_is_canonical(runtime, policy, container,
                                        zone->usable_pages)) {
    return false;
  }
  const uint32_t offset = active->cursor.next_slot.value - container.value;
  if (offset > policy->page_count || active->cursor.available_slots > offset) {
    return false;
  }
  (void)head;
  return policy->generation == snapshot.generation && policy->linked == 0U &&
         (policy->shared != 0U || active->local_return_count == 0U);
}

static bool nalloc_large_restore_segments(const nalloc_large_runtime *runtime,
                                          nalloc_page_id container,
                                          uint32_t container_pages,
                                          uint16_t published_count) {
  bool restored = true;
  for (uint16_t segment = 0U; segment < published_count; ++segment) {
    nalloc_slab_plane_records records;
    restored =
        nalloc_slab_plane_resolve(
            runtime->layout, nalloc_large_segment_control(container, segment),
            &records) &&
        nalloc_slab_plane_restore(records) && restored;
  }
  (void)container_pages;
  return restored;
}

static nalloc_large_result nalloc_large_activate_container(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, size_t container_min_bytes,
    nalloc_large_backing_policy backing_policy, uint32_t requested_pages,
    size_t size, size_t alignment, bool prepare_variable) {
  const size_t minimum = container_min_bytes < NALLOC_LARGE_CONTAINER_MIN_BYTES
                             ? NALLOC_LARGE_CONTAINER_MIN_BYTES
                             : container_min_bytes;
  const size_t target = size < minimum ? minimum : size;
  nalloc_large_zone_id zone = nalloc_large_zone_id_invalid();
  if (!nalloc_large_zone_try_map(target, alignment, &zone)) {
    return (nalloc_large_result){NALLOC_LARGE_UNSUPPORTED_SIZE, NALLOC_VM_OK};
  }
  const nalloc_large_zone_record *const zone_record =
      nalloc_large_zone_record_for(zone);
  const uint32_t extent_pages = zone_record->usable_pages;
  const bool shared = extent_pages == NALLOC_PAGE_CONTAINER_PAGES;
  const uint32_t governed_pages = shared ? extent_pages : requested_pages;
  if (requested_pages > extent_pages ||
      (extent_pages < NALLOC_PAGE_CONTAINER_PAGES && !shared)) {
    return (nalloc_large_result){NALLOC_LARGE_UNSUPPORTED_SIZE, NALLOC_VM_OK};
  }

  uint16_t group_count = 0U;
  if (!nalloc_large_partition_try_group_count(runtime->layout->geometry.profile,
                                              zone, &group_count) ||
      group_count == 0U) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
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
    return (nalloc_large_result){NALLOC_LARGE_UNAVAILABLE, NALLOC_VM_OK};
  }
  (void)extent;

  nalloc_large_activation activation = {0};
  nalloc_large_result result = nalloc_large_activate_retained_slot(
      runtime, owner, zone, container, governed_pages, true, backing_policy,
      &activation);
  if (result.outcome != NALLOC_LARGE_OK) {
    return activation.releasable ? nalloc_large_release_claim(
                                       runtime, zone, group, container, result)
                                 : result;
  }

  if (shared) {
    const nalloc_metadata_transaction_result prepared =
        nalloc_page_container_prepare(runtime->layout, runtime->backend, owner,
                                      container, governed_pages);
    if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY) {
      if (nalloc_large_head_abort_activate(activation.head, activation.stamp,
                                           activation.physical) ==
          NALLOC_LARGE_HEAD_OK) {
        return nalloc_large_release_claim(
            runtime, zone, group, container,
            nalloc_large_metadata_result(prepared));
      }
      (void)nalloc_large_head_quarantine(activation.head, activation.stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED,
                                   prepared.operation_status};
    }
  }

  const uint16_t segment_count =
      nalloc_large_container_segment_count(governed_pages);
  uint16_t published = 0U;
  for (uint16_t segment = 0U; segment < segment_count; ++segment) {
    const nalloc_page_id control =
        nalloc_large_segment_control(container, segment);
    nalloc_slab_plane_records records;
    const nalloc_metadata_transaction_result metadata =
        nalloc_slab_plane_prepare(runtime->layout, runtime->backend, control,
                                  owner, &records);
    if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY ||
        !nalloc_slab_plane_publish(
            &runtime->layout->geometry, control, owner,
            activation.stamp.generation,
            nalloc_large_container_segment_pages(governed_pages, segment),
            NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED, records)) {
      const bool restored = nalloc_large_restore_segments(
          runtime, container, governed_pages, published);
      if (restored && nalloc_large_head_abort_activate(
                          activation.head, activation.stamp,
                          activation.physical) == NALLOC_LARGE_HEAD_OK) {
        result =
            metadata.outcome == NALLOC_METADATA_TRANSACTION_READY
                ? (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK}
                : nalloc_large_metadata_result(metadata);
        return nalloc_large_release_claim(runtime, zone, group, container,
                                          result);
      }
      (void)nalloc_large_head_quarantine(activation.head, activation.stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING);
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED,
                                   metadata.operation_status};
    }
    ++published;
  }

  nalloc_large_container_policy *const policy =
      nalloc_large_container_policy_record(runtime, container);
  *policy = (nalloc_large_container_policy){0};
  policy->page_count = governed_pages;
  policy->generation = activation.stamp.generation;
  policy->shared = shared ? UINT8_C(1) : 0U;
  policy->slab_huge_advice_done =
      (activation.physical.flags & NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED) != 0U
          ? UINT8_C(1)
          : 0U;
  const nalloc_large_head_owned_fields marker = {
      .owner = owner,
      .control = nalloc_large_segment_control(container, 0U),
      .committed_pages = activation.physical.committed_pages,
      .numa_node = activation.physical.numa_node,
      .zone = zone,
      .flags = activation.physical.flags,
  };
  if (nalloc_large_head_publish_owned(activation.head, activation.stamp,
                                      marker) != NALLOC_LARGE_HEAD_OK) {
    (void)nalloc_large_restore_segments(runtime, container, governed_pages,
                                        published);
    *policy = (nalloc_large_container_policy){0};
    (void)nalloc_large_head_quarantine(activation.head, activation.stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }

  active->cursor = (nalloc_slab_cursor){0};
  active->local_return_count = 0U;
  if (prepare_variable &&
      !nalloc_large_reserve_cursor(runtime, policy, container, requested_pages,
                                   alignment, &active->cursor)) {
    (void)nalloc_large_head_quarantine(activation.head, activation.stamp,
                                       NALLOC_LARGE_HEAD_OWNED);
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  active->container = nalloc_slab_ref_from_page(container);
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

static bool
nalloc_large_deactivate_current(const nalloc_large_runtime *runtime,
                                nalloc_large_active *active,
                                nalloc_large_container_policy *policy) {
  if (nalloc_slab_ref_is_exhausted(active->container) || policy == NULL ||
      policy->linked != 0U) {
    return false;
  }
  const nalloc_page_id container = nalloc_slab_ref_page(active->container);
  nalloc_large_partition_route partition;
  if (nalloc_large_partition_try_classify(runtime->layout->geometry.profile,
                                          nalloc_geometry_chunk_id(container),
                                          &partition) !=
          NALLOC_LARGE_PARTITION_CHUNK_LARGE ||
      partition.chunk_offset != 0U) {
    return false;
  }
  const uint32_t container_pages =
      nalloc_large_zone_record_for(partition.zone)->usable_pages;
  if (!nalloc_large_policy_is_canonical(runtime, policy, container,
                                        container_pages)) {
    return false;
  }
  nalloc_large_container_policy *reuse_tail = NULL;
  if (!nalloc_large_reuse_tail_read(runtime, active, &reuse_tail)) {
    return false;
  }
  if (policy->shared != 0U && active->cursor.available_slots != 0U) {
    const nalloc_page_range unused = {
        nalloc_page_id_make(active->cursor.next_slot.value -
                            active->cursor.available_slots),
        active->cursor.available_slots};
    if (!nalloc_page_container_return(runtime->layout, container,
                                      policy->page_count, unused)) {
      return false;
    }
  }
  policy->next_candidate = nalloc_slab_ref_exhausted();
  policy->linked = UINT8_C(1);
  if (reuse_tail == NULL) {
    active->candidate_head = active->container;
  } else {
    reuse_tail->next_candidate = active->container;
  }
  active->candidate_tail = active->container;
  active->cursor = (nalloc_slab_cursor){0};
  active->container = nalloc_slab_ref_exhausted();
  active->local_return_count = 0U;
  return true;
}

static nalloc_large_result
nalloc_large_drain_container(const nalloc_large_runtime *runtime,
                             nalloc_owner_token owner, nalloc_page_id container,
                             nalloc_large_container_policy *policy,
                             nalloc_large_head_record **marker_head,
                             nalloc_large_head_snapshot *marker_snapshot,
                             nalloc_large_head_owned_fields *marker_fields,
                             nalloc_large_partition_route *partition) {
  if (!nalloc_large_container_marker_read(runtime, container, marker_head,
                                          marker_snapshot, marker_fields,
                                          partition) ||
      !nalloc_owner_token_equal(marker_fields->owner, owner) ||
      policy == NULL || policy->generation != marker_snapshot->generation) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  const uint32_t extent_pages =
      nalloc_large_zone_record_for(marker_fields->zone)->usable_pages;
  if (!nalloc_large_policy_is_canonical(runtime, policy, container,
                                        extent_pages)) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  const uint32_t container_pages = policy->page_count;
  const uint16_t segment_count =
      nalloc_large_container_segment_count(container_pages);
  nalloc_page_range returned = {nalloc_page_id_invalid(), 0U};
  for (uint16_t segment = 0U; segment < segment_count; ++segment) {
    const nalloc_page_id segment_first = nalloc_page_id_make(
        container.value + ((uint32_t)segment << NALLOC_CHUNK_PAGE_SHIFT));
    const uint16_t segment_pages =
        nalloc_large_container_segment_pages(container_pages, segment);
    const nalloc_slab_plane_records records = nalloc_slab_plane_records_at(
        runtime->layout, nalloc_large_segment_control(container, segment));
    uint64_t returned_words[NALLOC_SLAB_WORDS];
    nalloc_slab_drain_summary summary;
    if (!nalloc_owner_token_equal(records.head->owner, owner) ||
        records.head->generation != marker_snapshot->generation ||
        records.head->slot_count != segment_pages ||
        !nalloc_slab_try_drain(records.local, records.remote, segment_pages,
                               returned_words, &summary) ||
        summary.overlap || summary.out_of_shape) {
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
    for (uint8_t word = 0U; word < NALLOC_SLAB_WORDS; ++word) {
      uint64_t starts = returned_words[word];
      while (starts != 0U) {
        const uint16_t slot =
            (uint16_t)((uint16_t)word * UINT16_C(64) +
                       (uint16_t)nalloc_u64_trailing_zeroes(starts));
        const nalloc_page_id first =
            nalloc_page_id_make(segment_first.value + slot);
        const nalloc_page_descriptor descriptor =
            *nalloc_slot_range_descriptor_record(runtime->layout, first);
        const uint32_t count =
            nalloc_page_descriptor_slot_range_slot_count(descriptor);
        if (!nalloc_slot_range_descriptor_is_valid(runtime->layout, first,
                                                   descriptor) ||
            first.value < container.value ||
            count > container_pages - (first.value - container.value)) {
          return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
        }
        if (policy->shared != 0U && returned.page_count != 0U &&
            first.value != returned.first.value + returned.page_count) {
          if (first.value < returned.first.value + returned.page_count ||
              !nalloc_page_container_return(runtime->layout, container,
                                            container_pages, returned)) {
            return (nalloc_large_result){NALLOC_LARGE_QUARANTINED,
                                         NALLOC_VM_OK};
          }
          returned = (nalloc_page_range){nalloc_page_id_invalid(), 0U};
        }
        nalloc_slot_range_descriptor_retire(runtime->layout, first);
        if (policy->shared != 0U) {
          if (returned.page_count == 0U) {
            returned = (nalloc_page_range){first, count};
          } else {
            returned.page_count += count;
          }
        }
        starts &= starts - UINT64_C(1);
      }
    }
  }
  if (returned.page_count != 0U &&
      !nalloc_page_container_return(runtime->layout, container, container_pages,
                                    returned)) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

static bool nalloc_large_reuse_candidate_read(
    const nalloc_large_runtime *runtime, const nalloc_large_active *active,
    nalloc_slab_ref reference, nalloc_slab_ref *next,
    nalloc_large_container_policy **policy,
    nalloc_large_container_policy **tail, bool *last) {
  if (nalloc_slab_ref_is_exhausted(reference) ||
      !nalloc_large_reuse_tail_read(runtime, active, tail)) {
    return false;
  }
  *policy = nalloc_large_container_policy_record(
      runtime, nalloc_slab_ref_page(reference));
  *next = (*policy)->next_candidate;
  *last = reference.value == active->candidate_tail.value;
  return (*policy)->linked == UINT8_C(1) &&
         nalloc_slab_ref_is_exhausted(*next) == *last;
}

static void nalloc_large_reuse_move_candidate_to_tail(
    nalloc_large_active *active, nalloc_slab_ref reference,
    nalloc_slab_ref next, nalloc_large_container_policy *policy,
    nalloc_large_container_policy *prior, nalloc_large_container_policy *tail,
    bool last) {
  if (last) {
    return;
  }
  if (prior == NULL) {
    active->candidate_head = next;
  } else {
    prior->next_candidate = next;
  }
  policy->next_candidate = nalloc_slab_ref_exhausted();
  tail->next_candidate = reference;
  active->candidate_tail = reference;
}

static nalloc_large_result nalloc_large_retire_variable_container(
    const nalloc_large_runtime *runtime, nalloc_page_id container,
    nalloc_large_container_policy *policy,
    nalloc_large_head_record *marker_head,
    nalloc_large_head_snapshot marker_snapshot,
    nalloc_large_head_owned_fields marker,
    nalloc_large_partition_route partition) {
  if (!nalloc_large_container_is_empty(runtime, policy, container)) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  nalloc_large_head_owned_fields retiring;
  nalloc_large_head_stamp stamp;
  if (marker_snapshot.state != NALLOC_LARGE_HEAD_OWNED ||
      nalloc_large_head_begin_retire_owned(marker_head, &retiring, &stamp) !=
          NALLOC_LARGE_HEAD_OK ||
      retiring.control.value != marker.control.value ||
      retiring.zone.value != partition.zone.value) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  const uint32_t container_pages = policy->page_count;
  const uint16_t segment_count =
      nalloc_large_container_segment_count(container_pages);
  if (!nalloc_large_restore_segments(runtime, container, container_pages,
                                     segment_count)) {
    (void)nalloc_large_head_quarantine(marker_head, stamp,
                                       NALLOC_LARGE_HEAD_RETIRING);
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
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
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  if (!nalloc_large_pool_try_release_extent(runtime->pool, partition.zone,
                                            partition.group, container)) {
    (void)nalloc_large_head_quarantine(marker_head, stamp,
                                       NALLOC_LARGE_HEAD_AVAILABLE);
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  *policy = (nalloc_large_container_policy){0};
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

static void nalloc_large_append_skipped(const nalloc_large_runtime *runtime,
                                        nalloc_large_active *active,
                                        const nalloc_slab_ref *skipped,
                                        uint8_t skipped_count) {
  if (skipped_count == 0U) {
    return;
  }
  for (uint8_t index = 0U; index < skipped_count; ++index) {
    nalloc_large_container_policy *const policy =
        nalloc_large_container_policy_record(
            runtime, nalloc_slab_ref_page(skipped[index]));
    policy->next_candidate = index + UINT8_C(1) < skipped_count
                                 ? skipped[index + UINT8_C(1)]
                                 : nalloc_slab_ref_exhausted();
    policy->linked = UINT8_C(1);
  }
  if (nalloc_slab_ref_is_exhausted(active->candidate_head)) {
    active->candidate_head = skipped[0];
  } else {
    nalloc_large_container_policy_record(
        runtime, nalloc_slab_ref_page(active->candidate_tail))
        ->next_candidate = skipped[0];
  }
  active->candidate_tail = skipped[skipped_count - UINT8_C(1)];
}

static bool nalloc_large_reserve_slab_from_container(
    const nalloc_large_runtime *runtime,
    const nalloc_large_container_policy *policy, nalloc_page_id container,
    uint16_t page_count, nalloc_page_id *first) {
  if (policy->shared == 0U ||
      policy->page_count != NALLOC_PAGE_CONTAINER_PAGES) {
    return false;
  }
  for (uint8_t chunk = 0U; chunk < NALLOC_PAGE_CONTAINER_CHUNKS; ++chunk) {
    const nalloc_page_id chunk_first = nalloc_page_id_make(
        container.value + (uint32_t)chunk * NALLOC_CHUNK_PAGES);
    nalloc_page_range blocked[2];
    uint8_t blocked_count = 0U;
    nalloc_page_range range;
    while (nalloc_page_container_reserve(runtime->layout, chunk_first,
                                         NALLOC_CHUNK_PAGES, page_count,
                                         UINT32_C(1), false, &range)) {
      const uint16_t local = nalloc_geometry_page_in_chunk(range.first).value;
      if (local != UINT16_C(1) && local != UINT16_C(2)) {
        bool restored = true;
        for (uint8_t index = 0U; index < blocked_count; ++index) {
          restored = nalloc_page_container_return(runtime->layout, chunk_first,
                                                  NALLOC_CHUNK_PAGES,
                                                  blocked[index]) &&
                     restored;
        }
        if (!restored) {
          return false;
        }
        *first = range.first;
        return true;
      }
      if (blocked_count == (uint8_t)(sizeof(blocked) / sizeof(blocked[0]))) {
        break;
      }
      blocked[blocked_count++] = range;
    }
    for (uint8_t index = 0U; index < blocked_count; ++index) {
      if (!nalloc_page_container_return(runtime->layout, chunk_first,
                                        NALLOC_CHUNK_PAGES, blocked[index])) {
        return false;
      }
    }
  }
  return false;
}

/* The owner has selected this shared container for fixed-slot slabs. Apply
 * the dense backing policy once, after retention chose the container and
 * before the first child slab is published. Advice is best-effort and does
 * not alter page ownership or allocation success. */
static void
nalloc_large_advise_slab_container(const nalloc_large_runtime *runtime,
                                   nalloc_large_container_policy *policy,
                                   nalloc_page_id container) {
  if (policy->slab_huge_advice_done != 0U) {
    return;
  }
  const uintptr_t payload =
      nalloc_geometry_page_address(&runtime->layout->geometry, container);
  (void)nalloc_large_advise_payload(runtime, payload,
                                    NALLOC_LARGE_CONTAINER_MIN_BYTES, 0U, false,
                                    NALLOC_LARGE_BACKING_PREFER_HUGE);
  policy->slab_huge_advice_done = UINT8_C(1);
}

typedef uint8_t nalloc_large_reservation_kind;
#define NALLOC_LARGE_RESERVE_VARIABLE UINT8_C(0)
#define NALLOC_LARGE_RESERVE_SLAB UINT8_C(1)

static nalloc_large_result nalloc_large_select_candidate(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, nalloc_large_reservation_kind kind,
    uint32_t page_count, size_t alignment, nalloc_page_id *slab_first) {
  if (!nalloc_slab_ref_is_exhausted(active->container)) {
    const nalloc_page_id container = nalloc_slab_ref_page(active->container);
    nalloc_large_container_policy *const policy =
        nalloc_large_container_policy_record(runtime, container);
    if (kind == NALLOC_LARGE_RESERVE_SLAB &&
        active->cursor.available_slots == 0U &&
        nalloc_large_reserve_slab_from_container(
            runtime, policy, container, (uint16_t)page_count, slab_first)) {
      return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
    }
    if (!nalloc_large_deactivate_current(runtime, active, policy)) {
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
  }

  nalloc_slab_ref skipped[NALLOC_LARGE_CANDIDATE_SCAN_BUDGET] = {{0U}};
  uint8_t skipped_count = 0U;
  for (uint8_t attempt = 0U;
       attempt < NALLOC_LARGE_CANDIDATE_SCAN_BUDGET &&
       !nalloc_slab_ref_is_exhausted(active->candidate_head);
       ++attempt) {
    const nalloc_slab_ref reference = active->candidate_head;
    const nalloc_page_id container = nalloc_slab_ref_page(reference);
    nalloc_large_container_policy *const policy =
        nalloc_large_container_policy_record(runtime, container);
    if (policy->linked != UINT8_C(1)) {
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
    active->candidate_head = policy->next_candidate;
    if (nalloc_slab_ref_is_exhausted(active->candidate_head)) {
      active->candidate_tail = nalloc_slab_ref_exhausted();
    }
    policy->next_candidate = nalloc_slab_ref_exhausted();
    policy->linked = 0U;

    nalloc_large_head_record *marker_head = NULL;
    nalloc_large_head_snapshot marker_snapshot;
    nalloc_large_head_owned_fields marker;
    nalloc_large_partition_route partition;
    nalloc_large_result result = nalloc_large_drain_container(
        runtime, owner, container, policy, &marker_head, &marker_snapshot,
        &marker, &partition);
    if (result.outcome != NALLOC_LARGE_OK) {
      return result;
    }
    nalloc_slab_cursor cursor = {0};
    const bool reserved =
        kind == NALLOC_LARGE_RESERVE_SLAB
            ? nalloc_large_reserve_slab_from_container(
                  runtime, policy, container, (uint16_t)page_count, slab_first)
            : nalloc_large_reserve_cursor(runtime, policy, container,
                                          page_count, alignment, &cursor);
    if (reserved) {
      active->container = reference;
      active->cursor = kind == NALLOC_LARGE_RESERVE_SLAB
                           ? (nalloc_slab_cursor){container, 0U}
                           : cursor;
      active->local_return_count = 0U;
      nalloc_large_append_skipped(runtime, active, skipped, skipped_count);
      return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
    }
    if (kind == NALLOC_LARGE_RESERVE_VARIABLE &&
        nalloc_large_container_is_empty(runtime, policy, container)) {
      result = nalloc_large_retire_variable_container(
          runtime, container, policy, marker_head, marker_snapshot, marker,
          partition);
      if (result.outcome != NALLOC_LARGE_OK) {
        return result;
      }
    } else {
      skipped[skipped_count++] = reference;
    }
  }
  nalloc_large_append_skipped(runtime, active, skipped, skipped_count);
  return (nalloc_large_result){NALLOC_LARGE_UNAVAILABLE, NALLOC_VM_OK};
}

nalloc_large_result nalloc_large_reserve_slab_pages(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, uint16_t page_count, nalloc_page_id *first) {
  if (!nalloc_large_runtime_is_canonical(runtime) || active == NULL ||
      first == NULL || !nalloc_owner_token_is_valid(owner) ||
      page_count == 0U || page_count > NALLOC_CHUNK_PAGES) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  const nalloc_large_result selected = nalloc_large_select_candidate(
      runtime, owner, active, NALLOC_LARGE_RESERVE_SLAB, page_count,
      runtime->layout->page_size, first);
  if (selected.outcome == NALLOC_LARGE_OK) {
    const nalloc_page_id container = nalloc_slab_ref_page(active->container);
    nalloc_large_advise_slab_container(
        runtime, nalloc_large_container_policy_record(runtime, container),
        container);
    return selected;
  }
  if (selected.outcome != NALLOC_LARGE_UNAVAILABLE) {
    return selected;
  }

  const size_t size = (size_t)page_count * runtime->layout->page_size;
  nalloc_large_result activated = nalloc_large_activate_container(
      runtime, owner, active, NALLOC_LARGE_CONTAINER_MIN_BYTES,
      NALLOC_LARGE_BACKING_PREFER_HUGE, page_count, size,
      runtime->layout->page_size, false);
  if (activated.outcome != NALLOC_LARGE_OK) {
    return activated;
  }
  const nalloc_page_id container = nalloc_slab_ref_page(active->container);
  nalloc_large_container_policy *const policy =
      nalloc_large_container_policy_record(runtime, container);
  if (!nalloc_large_reserve_slab_from_container(runtime, policy, container,
                                                page_count, first)) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  nalloc_large_advise_slab_container(runtime, policy, container);
  active->cursor = (nalloc_slab_cursor){container, 0U};
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

bool nalloc_large_return_slab_pages(const nalloc_large_runtime *runtime,
                                    nalloc_page_id first, uint16_t page_count) {
  nalloc_large_partition_route route;
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_page_id_is_valid(first) || page_count == 0U ||
      page_count > NALLOC_CHUNK_PAGES ||
      nalloc_large_partition_try_classify(
          runtime->layout->geometry.profile, nalloc_geometry_chunk_id(first),
          &route) != NALLOC_LARGE_PARTITION_CHUNK_LARGE ||
      nalloc_large_zone_record_for(route.zone)->usable_pages !=
          NALLOC_PAGE_CONTAINER_PAGES) {
    return false;
  }
  const nalloc_page_id container = nalloc_page_id_make(
      (nalloc_geometry_chunk_id(first).value - route.chunk_offset)
      << NALLOC_CHUNK_PAGE_SHIFT);
  return nalloc_page_container_return(runtime->layout, container,
                                      NALLOC_PAGE_CONTAINER_PAGES,
                                      (nalloc_page_range){first, page_count});
}

nalloc_large_result nalloc_large_reclaim_owner_empty_containers(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, uint8_t container_limit, uint32_t page_limit,
    bool preserve_one, uint32_t *reclaimed_pages) {
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(owner) || active == NULL ||
      container_limit == 0U ||
      container_limit > NALLOC_LARGE_CANDIDATE_SCAN_BUDGET ||
      page_limit == 0U || page_limit > NALLOC_LARGE_DESCRIPTOR_PAGE_COUNT_MAX ||
      reclaimed_pages == NULL) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }

  uint32_t drained_pages = 0U;
  uint32_t reclaimed = 0U;
  if (!nalloc_slab_ref_is_exhausted(active->container)) {
    const nalloc_page_id container = nalloc_slab_ref_page(active->container);
    if (!nalloc_large_deactivate_current(
            runtime, active,
            nalloc_large_container_policy_record(runtime, container))) {
      *reclaimed_pages = 0U;
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
  } else {
    nalloc_large_container_policy *tail = NULL;
    if (!nalloc_large_reuse_tail_read(runtime, active, &tail)) {
      *reclaimed_pages = 0U;
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
  }

  nalloc_slab_ref prior_reference = nalloc_slab_ref_exhausted();
  nalloc_slab_ref reference = active->candidate_head;
  nalloc_large_container_policy *prior = NULL;
  bool preserved = false;
  for (uint8_t inspected = 0U;
       inspected < container_limit && !nalloc_slab_ref_is_exhausted(reference);
       ++inspected) {
    nalloc_slab_ref next = nalloc_slab_ref_exhausted();
    nalloc_large_container_policy *policy = NULL;
    nalloc_large_container_policy *tail = NULL;
    bool last = false;
    if (!nalloc_large_reuse_candidate_read(runtime, active, reference, &next,
                                           &policy, &tail, &last)) {
      *reclaimed_pages = reclaimed;
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }

    const nalloc_page_id container = nalloc_slab_ref_page(reference);
    nalloc_large_head_record *marker_head = NULL;
    nalloc_large_head_snapshot marker_snapshot;
    nalloc_large_head_owned_fields marker;
    nalloc_large_partition_route partition;
    if (!nalloc_large_container_marker_read(runtime, container, &marker_head,
                                            &marker_snapshot, &marker,
                                            &partition) ||
        !nalloc_owner_token_equal(marker.owner, owner) ||
        policy->generation != marker_snapshot.generation) {
      *reclaimed_pages = reclaimed;
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
    const uint32_t container_pages = policy->page_count;
    const bool sparse_vma =
        (marker.flags & NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED) == 0U;
    if (preserve_one && !preserved && (sparse_vma || last)) {
      if (!nalloc_large_container_is_empty(runtime, policy, container) &&
          container_pages <= page_limit - drained_pages) {
        const nalloc_large_result result = nalloc_large_drain_container(
            runtime, owner, container, policy, &marker_head, &marker_snapshot,
            &marker, &partition);
        if (result.outcome != NALLOC_LARGE_OK) {
          *reclaimed_pages = reclaimed;
          return result;
        }
        drained_pages += container_pages;
      }
      prior_reference = reference;
      prior = policy;
      preserved = true;
      reference = next;
      continue;
    }
    if (container_pages > page_limit - drained_pages) {
      nalloc_large_reuse_move_candidate_to_tail(active, reference, next, policy,
                                                prior, tail, last);
      reference = next;
      continue;
    }

    nalloc_large_result result = nalloc_large_drain_container(
        runtime, owner, container, policy, &marker_head, &marker_snapshot,
        &marker, &partition);
    if (result.outcome != NALLOC_LARGE_OK) {
      *reclaimed_pages = reclaimed;
      return result;
    }
    drained_pages += container_pages;
    if (!nalloc_large_container_is_empty(runtime, policy, container)) {
      nalloc_large_reuse_move_candidate_to_tail(active, reference, next, policy,
                                                prior, tail, last);
      reference = next;
      continue;
    }

    result = nalloc_large_retire_variable_container(
        runtime, container, policy, marker_head, marker_snapshot, marker,
        partition);
    if (result.outcome != NALLOC_LARGE_OK) {
      *reclaimed_pages = reclaimed;
      return result;
    }
    if (prior == NULL) {
      active->candidate_head = next;
    } else {
      prior->next_candidate = next;
    }
    if (last) {
      active->candidate_tail = prior_reference;
    }
    reference = next;

    uint32_t extent_pages = 0U;
    result = nalloc_large_reclaim_extent(runtime, container,
                                         page_limit - reclaimed, &extent_pages);
    if (result.outcome == NALLOC_LARGE_UNAVAILABLE ||
        result.outcome == NALLOC_LARGE_RETRYABLE) {
      continue;
    }
    if (result.outcome != NALLOC_LARGE_OK || extent_pages == 0U ||
        extent_pages > page_limit - reclaimed) {
      *reclaimed_pages = reclaimed;
      return result.outcome == NALLOC_LARGE_OK
                 ? (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK}
                 : result;
    }
    reclaimed += extent_pages;
  }
  *reclaimed_pages = reclaimed;
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

nalloc_large_result nalloc_large_allocate_transition(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_large_active *active, size_t container_min_bytes,
    nalloc_large_backing_policy backing_policy, uint32_t page_count,
    size_t size, size_t alignment, uintptr_t *address) {
  uint32_t request_pages = 0U;
  size_t span_bytes = 0U;
  if (!nalloc_large_runtime_is_canonical(runtime) || active == NULL ||
      address == NULL || !nalloc_owner_token_is_valid(owner) ||
      container_min_bytes == 0U ||
      container_min_bytes > NALLOC_LARGE_ZONE_MAX_BYTES ||
      backing_policy > NALLOC_LARGE_BACKING_AVOID_HUGE ||
      !nalloc_size_is_power_of_two(alignment) ||
      !nalloc_large_request_pages(size, &request_pages, &span_bytes) ||
      request_pages != page_count) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  (void)span_bytes;

  const nalloc_large_result selected = nalloc_large_select_candidate(
      runtime, owner, active, NALLOC_LARGE_RESERVE_VARIABLE, page_count,
      alignment, NULL);
  if (selected.outcome == NALLOC_LARGE_OK) {
    if (!nalloc_large_allocate_active(runtime, active, page_count, size,
                                      alignment, address)) {
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
    return selected;
  }
  if (selected.outcome != NALLOC_LARGE_UNAVAILABLE) {
    return selected;
  }

  nalloc_large_result activated = nalloc_large_activate_container(
      runtime, owner, active, container_min_bytes, backing_policy, page_count,
      size, alignment, true);
  if (activated.outcome != NALLOC_LARGE_OK) {
    return activated;
  }
  if (!nalloc_large_allocate_active(runtime, active, page_count, size,
                                    alignment, address)) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_large_result
nalloc_large_try_deallocate(const nalloc_large_runtime *runtime,
                            nalloc_owner_token current_owner,
                            uintptr_t address) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor;
  uintptr_t expected = 0U;
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(current_owner) ||
      !nalloc_geometry_try_page_id(&runtime->layout->geometry, address,
                                   &page) ||
      !nalloc_geometry_try_page_address(&runtime->layout->geometry, page,
                                        &expected) ||
      expected != address ||
      !nalloc_slot_range_descriptor_resolve(runtime->layout, page,
                                            &descriptor)) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  nalloc_large_partition_route partition;
  if (nalloc_large_partition_try_classify(
          runtime->layout->geometry.profile, nalloc_geometry_chunk_id(page),
          &partition) != NALLOC_LARGE_PARTITION_CHUNK_LARGE) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(page);
  const nalloc_page_id control = nalloc_page_id_make(
      (chunk.value << NALLOC_CHUNK_PAGE_SHIFT) + UINT32_C(1));
  nalloc_slab_plane_records records;
  const uint16_t start_slot = nalloc_geometry_page_in_chunk(page).value;
  if (!nalloc_slab_plane_resolve(runtime->layout, control, &records) ||
      start_slot >= records.head->slot_count) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  const bool local =
      nalloc_owner_token_equal(records.head->owner, current_owner);
  const bool returned =
      local ? nalloc_slab_try_return_local(records.local,
                                           records.head->slot_count, start_slot)
            : nalloc_slab_try_return_remote(
                  records.remote, records.head->slot_count, start_slot);
  return (nalloc_large_result){
      returned ? NALLOC_LARGE_OK : NALLOC_LARGE_INVALID,
      returned ? NALLOC_VM_OK : NALLOC_VM_INVALID_ARGUMENT};
}

nalloc_large_result
nalloc_large_reclaim_extent(const nalloc_large_runtime *runtime,
                            nalloc_page_id anchor, uint32_t page_limit,
                            uint32_t *reclaimed_pages) {
  nalloc_large_partition_route partition;
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_page_id_is_valid(anchor) || page_limit == 0U ||
      reclaimed_pages == NULL ||
      nalloc_geometry_page_in_chunk(anchor).value != 0U ||
      nalloc_large_partition_try_classify(
          runtime->layout->geometry.profile, nalloc_geometry_chunk_id(anchor),
          &partition) != NALLOC_LARGE_PARTITION_CHUNK_LARGE ||
      partition.chunk_offset != 0U) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }

  nalloc_page_id claimed = nalloc_page_id_invalid();
  if (!nalloc_large_pool_try_claim_extent(runtime->pool, partition.zone,
                                          partition.group, partition.extent,
                                          &claimed)) {
    return (nalloc_large_result){NALLOC_LARGE_UNAVAILABLE, NALLOC_VM_OK};
  }
  if (claimed.value != anchor.value) {
    return nalloc_large_release_claim(
        runtime, partition.zone, partition.group, claimed,
        (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK});
  }

  nalloc_large_head_record *head = NULL;
  if (!nalloc_large_plane_resolve(runtime->layout, anchor, &head)) {
    return nalloc_large_release_claim(
        runtime, partition.zone, partition.group, anchor,
        (nalloc_large_result){NALLOC_LARGE_UNAVAILABLE, NALLOC_VM_OK});
  }

  /* The exact pool acquire observes prior retirement and excludes conforming
   * activation, so AVAILABLE physical fields are stable through the head CAS.
   */
  nalloc_large_head_snapshot snapshot;
  nalloc_large_head_physical observed;
  if (!nalloc_large_head_snapshot_read(head, &snapshot)) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  if (snapshot.state == NALLOC_LARGE_HEAD_UNINITIALIZED) {
    return nalloc_large_release_claim(
        runtime, partition.zone, partition.group, anchor,
        (nalloc_large_result){NALLOC_LARGE_UNAVAILABLE, NALLOC_VM_OK});
  }
  if (snapshot.state != NALLOC_LARGE_HEAD_AVAILABLE ||
      !nalloc_large_head_physical_read(head, snapshot, &observed) ||
      head->zone.value != partition.zone.value) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  if (observed.committed_pages == 0U || observed.committed_pages > page_limit) {
    return nalloc_large_release_claim(
        runtime, partition.zone, partition.group, anchor,
        (nalloc_large_result){NALLOC_LARGE_UNAVAILABLE, NALLOC_VM_OK});
  }

  nalloc_large_head_physical physical = {0};
  nalloc_large_head_stamp stamp = {0};
  const nalloc_large_head_result begun =
      nalloc_large_head_begin_activate(head, partition.zone, &physical, &stamp);
  if (begun != NALLOC_LARGE_HEAD_OK) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }

  const uint32_t extent_pages =
      nalloc_large_zone_record_for(partition.zone)->usable_pages;
  uintptr_t payload = 0U;
  uintptr_t payload_end = 0U;
  uintptr_t window_end = 0U;
  size_t bytes = 0U;
  if (physical.committed_pages > extent_pages ||
      !nalloc_geometry_try_page_address(&runtime->layout->geometry, anchor,
                                        &payload) ||
      !nalloc_size_try_multiply((size_t)physical.committed_pages,
                                runtime->layout->page_size, &bytes) ||
      bytes == 0U ||
      !nalloc_uintptr_try_range_end(payload, bytes, &payload_end) ||
      !nalloc_uintptr_try_range_end(runtime->layout->geometry.user_base,
                                    runtime->layout->geometry.window_bytes,
                                    &window_end) ||
      payload_end > window_end ||
      !nalloc_large_descriptor_try_free_prefix(
          runtime->layout, anchor, extent_pages, physical.committed_pages)) {
    (void)nalloc_large_descriptor_try_quarantine(runtime->layout, anchor,
                                                 extent_pages);
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }

  const nalloc_vm_status decommitted =
      nalloc_vm_decommit(runtime->backend, payload, bytes);
  if (decommitted != NALLOC_VM_OK) {
    (void)nalloc_large_descriptor_abort_decommit(
        runtime->layout, anchor, extent_pages, physical.committed_pages);
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, decommitted};
  }
  /* Reuse the existing INITIALIZING -> AVAILABLE physical publisher. */
  const nalloc_large_head_physical empty_physical = {0U, 0U, 0U, 0U};
  if (!nalloc_large_descriptor_finish_decommit(
          runtime->layout, anchor, extent_pages, physical.committed_pages) ||
      nalloc_large_head_abort_activate(head, stamp, empty_physical) !=
          NALLOC_LARGE_HEAD_OK) {
    (void)nalloc_large_descriptor_abort_decommit(
        runtime->layout, anchor, extent_pages, physical.committed_pages);
    (void)nalloc_large_head_quarantine(head, stamp,
                                       NALLOC_LARGE_HEAD_INITIALIZING);
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  if (!nalloc_large_pool_try_release_extent(runtime->pool, partition.zone,
                                            partition.group, anchor)) {
    nalloc_page_id reclaimed = nalloc_page_id_invalid();
    if (nalloc_large_pool_try_claim_extent(runtime->pool, partition.zone,
                                           partition.group, partition.extent,
                                           &reclaimed) &&
        reclaimed.value == anchor.value) {
      (void)nalloc_large_descriptor_try_quarantine(runtime->layout, anchor,
                                                   extent_pages);
      (void)nalloc_large_head_quarantine(head, stamp,
                                         NALLOC_LARGE_HEAD_AVAILABLE);
    }
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  *reclaimed_pages = physical.committed_pages;
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

bool nalloc_large_usable_size(const nalloc_large_runtime *runtime,
                              uintptr_t address, size_t *usable_size) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor;
  uintptr_t expected = 0U;
  nalloc_large_partition_route partition;
  size_t bytes = 0U;
  if (usable_size == NULL || !nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_geometry_try_page_id(&runtime->layout->geometry, address,
                                   &page) ||
      !nalloc_geometry_try_page_address(&runtime->layout->geometry, page,
                                        &expected) ||
      expected != address ||
      !nalloc_slot_range_descriptor_resolve(runtime->layout, page,
                                            &descriptor) ||
      nalloc_large_partition_try_classify(
          runtime->layout->geometry.profile, nalloc_geometry_chunk_id(page),
          &partition) != NALLOC_LARGE_PARTITION_CHUNK_LARGE ||
      !nalloc_size_try_multiply(
          nalloc_page_descriptor_slot_range_slot_count(descriptor),
          runtime->layout->page_size, &bytes)) {
    return false;
  }
  *usable_size = bytes;
  return true;
}

static bool nalloc_large_candidate_chain_is_canonical(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_slab_ref first, nalloc_slab_ref tail) {
  nalloc_slab_ref cursor = first;
  nalloc_slab_ref last = nalloc_slab_ref_exhausted();
  for (uint32_t visited = 0U; visited < NALLOC_LARGE_CONTAINER_CHAIN_CAPACITY &&
                              !nalloc_slab_ref_is_exhausted(cursor);
       ++visited) {
    const nalloc_page_id container = nalloc_slab_ref_page(cursor);
    nalloc_large_head_record *marker_head = NULL;
    nalloc_large_head_snapshot marker_snapshot;
    nalloc_large_head_owned_fields marker;
    nalloc_large_partition_route partition;
    if (!nalloc_large_container_marker_read(runtime, container, &marker_head,
                                            &marker_snapshot, &marker,
                                            &partition) ||
        !nalloc_owner_token_equal(marker.owner, owner)) {
      return false;
    }
    const nalloc_large_container_policy *const policy =
        nalloc_large_container_policy_record(runtime, container);
    if (policy->generation != marker_snapshot.generation ||
        policy->linked != UINT8_C(1) ||
        !nalloc_large_policy_is_canonical(
            runtime, policy, container,
            nalloc_large_zone_record_for(marker.zone)->usable_pages)) {
      return false;
    }
    last = cursor;
    cursor = policy->next_candidate;
    (void)marker_head;
    (void)partition;
  }
  return nalloc_slab_ref_is_exhausted(cursor) &&
         (nalloc_slab_ref_is_exhausted(first)
              ? nalloc_slab_ref_is_exhausted(tail)
              : last.value == tail.value);
}

nalloc_large_result
nalloc_large_reconcile_owner(const nalloc_large_runtime *runtime,
                             nalloc_owner_token owner,
                             nalloc_large_active *active, bool *has_live) {
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(owner) || active == NULL ||
      has_live == NULL) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  if (!nalloc_slab_ref_is_exhausted(active->container)) {
    const nalloc_page_id container = nalloc_slab_ref_page(active->container);
    if (!nalloc_large_deactivate_current(
            runtime, active,
            nalloc_large_container_policy_record(runtime, container))) {
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
  }
  if (!nalloc_large_candidate_chain_is_canonical(
          runtime, owner, active->candidate_head, active->candidate_tail)) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }

  bool live = false;
  nalloc_slab_ref prior = nalloc_slab_ref_exhausted();
  nalloc_slab_ref cursor = active->candidate_head;
  while (!nalloc_slab_ref_is_exhausted(cursor)) {
    const nalloc_page_id container = nalloc_slab_ref_page(cursor);
    nalloc_large_container_policy *const policy =
        nalloc_large_container_policy_record(runtime, container);
    const nalloc_slab_ref next = policy->next_candidate;
    nalloc_large_head_record *marker_head = NULL;
    nalloc_large_head_snapshot marker_snapshot;
    nalloc_large_head_owned_fields marker;
    nalloc_large_partition_route partition;
    nalloc_large_result result = nalloc_large_drain_container(
        runtime, owner, container, policy, &marker_head, &marker_snapshot,
        &marker, &partition);
    if (result.outcome != NALLOC_LARGE_OK) {
      return result;
    }
    if (!nalloc_large_container_is_empty(runtime, policy, container)) {
      live = true;
      prior = cursor;
      cursor = next;
      continue;
    }
    result = nalloc_large_retire_variable_container(
        runtime, container, policy, marker_head, marker_snapshot, marker,
        partition);
    if (result.outcome != NALLOC_LARGE_OK) {
      return result;
    }
    if (nalloc_slab_ref_is_exhausted(prior)) {
      active->candidate_head = next;
    } else {
      nalloc_large_container_policy_record(runtime, nalloc_slab_ref_page(prior))
          ->next_candidate = next;
    }
    if (nalloc_slab_ref_is_exhausted(next)) {
      active->candidate_tail = prior;
    }
    cursor = next;
  }
  *has_live = live;
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

static nalloc_large_result nalloc_large_reconcile_abandoned_slabs(
    const nalloc_large_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_id container, const nalloc_large_container_policy *policy) {
  if (policy->shared == 0U) {
    return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
  }
  nalloc_page_arena empty_arena;
  if (!nalloc_page_arena_initialize(&empty_arena, owner)) {
    return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
  }
  for (uint32_t offset = 0U; offset < policy->page_count;) {
    const nalloc_page_id page = nalloc_page_id_make(container.value + offset);
    const nalloc_page_descriptor descriptor =
        *nalloc_slot_range_descriptor_record(runtime->layout, page);
    if (nalloc_page_descriptor_kind(descriptor) != NALLOC_PAGE_KIND_SLAB) {
      ++offset;
      continue;
    }
    const nalloc_class_id size_class =
        nalloc_page_descriptor_slab_class(descriptor);
    const nalloc_size_class_record *const record =
        nalloc_size_class_try_record(size_class);
    if (record == NULL ||
        nalloc_page_descriptor_slab_anchor(descriptor).value !=
            nalloc_geometry_page_in_chunk(page).value ||
        !nalloc_owner_token_equal(nalloc_page_descriptor_slab_owner(descriptor),
                                  owner)) {
      ++offset;
      continue;
    }
    nalloc_bitmap_drain_result drained;
    nalloc_small_slab_snapshot snapshot;
    if (!nalloc_small_slab_try_drain_remote(runtime->layout, owner, size_class,
                                            page, &drained) ||
        drained.overlap_with_local ||
        nalloc_small_slab_try_snapshot(runtime->layout, owner, page,
                                       &snapshot) !=
            NALLOC_SMALL_SLAB_PROBE_READY) {
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
    if (snapshot.available == nalloc_size_class_slot_count(record) &&
        snapshot.remote_pending == 0U &&
        !nalloc_small_slab_retire_empty(&empty_arena, runtime->layout,
                                        size_class, page)) {
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
    }
    offset += record->slab_pages;
  }
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}

nalloc_large_result
nalloc_large_reconcile_abandoned(const nalloc_large_runtime *runtime,
                                 nalloc_owner_token owner, bool *has_live) {
  nalloc_large_pool_components components;
  if (!nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(owner) || has_live == NULL ||
      !nalloc_large_pool_resolve(runtime->pool, &components)) {
    return (nalloc_large_result){NALLOC_LARGE_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  bool live = false;
  for (uint16_t group_index = 0U; group_index < components.group_count;
       ++group_index) {
    nalloc_large_zone_snapshot group;
    if (!nalloc_large_zone_group_snapshot_read(&components.groups[group_index],
                                               &group)) {
      return (nalloc_large_result){NALLOC_LARGE_QUARANTINED, NALLOC_VM_OK};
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
      nalloc_large_head_owned_fields marker;
      nalloc_large_partition_route partition;
      if (!nalloc_large_container_marker_read(runtime, container, &marker_head,
                                              &marker_snapshot, &marker,
                                              &partition) ||
          !nalloc_owner_token_equal(marker.owner, owner)) {
        continue;
      }
      nalloc_large_container_policy *const policy =
          nalloc_large_container_policy_record(runtime, container);
      policy->linked = 0U;
      policy->next_candidate = nalloc_slab_ref_exhausted();
      nalloc_large_result result = nalloc_large_drain_container(
          runtime, owner, container, policy, &marker_head, &marker_snapshot,
          &marker, &partition);
      if (result.outcome != NALLOC_LARGE_OK) {
        return result;
      }
      result = nalloc_large_reconcile_abandoned_slabs(runtime, owner, container,
                                                      policy);
      if (result.outcome != NALLOC_LARGE_OK) {
        return result;
      }
      if (nalloc_large_container_is_empty(runtime, policy, container)) {
        result = nalloc_large_retire_variable_container(
            runtime, container, policy, marker_head, marker_snapshot, marker,
            partition);
        if (result.outcome != NALLOC_LARGE_OK) {
          return result;
        }
      } else {
        live = true;
      }
    }
  }
  *has_live = live;
  return (nalloc_large_result){NALLOC_LARGE_OK, NALLOC_VM_OK};
}
