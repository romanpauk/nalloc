#include "nalloc/internal/page_slot.h"

#include <limits.h>

#include "nalloc/internal/bits.h"
#include "nalloc/internal/extent_descriptor.h"
#include "nalloc/internal/extent_plane.h"
#include "nalloc/internal/small_slab.h"

_Static_assert(NALLOC_EXTENT_HEAD_FLAG_COMMITTED ==
                       NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED &&
                   NALLOC_EXTENT_HEAD_FLAG_ZEROED ==
                       NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED,
               "extent-head and descriptor payload flags must agree");

bool nalloc_page_slot_runtime_is_canonical(
    const nalloc_page_slot_runtime *runtime) {
  return runtime != NULL && runtime->layout != NULL && runtime->pool != NULL &&
         nalloc_vm_backend_is_complete(runtime->backend) &&
         nalloc_extent_pool_is_published(runtime->pool) &&
         runtime->layout->page_size == NALLOC_EXTENT_PAGE_BYTES &&
         runtime->layout->geometry.page_shift == NALLOC_EXTENT_PAGE_SHIFT &&
         runtime->layout->geometry.profile == runtime->pool->profile &&
         runtime->layout->geometry.chunk_count ==
             nalloc_extent_partition_records[runtime->pool->profile]
                 .chunk_count &&
         runtime->layout->ordinary_chunk_count ==
             nalloc_extent_partition_records[runtime->pool->profile]
                 .ordinary_chunk_count;
}

_Static_assert(NALLOC_METADATA_TRANSACTION_SKIPPED + UINT8_C(1) ==
                       NALLOC_PAGE_SLOT_UNAVAILABLE &&
                   NALLOC_METADATA_TRANSACTION_RETRYABLE + UINT8_C(1) ==
                       NALLOC_PAGE_SLOT_RETRYABLE &&
                   NALLOC_METADATA_TRANSACTION_QUARANTINED + UINT8_C(1) ==
                       NALLOC_PAGE_SLOT_QUARANTINED,
               "metadata retry outcomes have a fixed status offset");

static nalloc_page_slot_status
nalloc_page_slot_metadata_status(nalloc_metadata_transaction_result status) {
  const nalloc_page_slot_outcome outcome =
      status.outcome == NALLOC_METADATA_TRANSACTION_READY ||
              status.outcome == NALLOC_METADATA_TRANSACTION_INVALID
          ? NALLOC_PAGE_SLOT_INVALID
          : (nalloc_page_slot_outcome)(status.outcome + UINT8_C(1));
  return (nalloc_page_slot_status){outcome, status.operation_status};
}

static nalloc_page_slot_status nalloc_page_slot_release_claim(
    const nalloc_page_slot_runtime *runtime,
    nalloc_extent_class_id extent_class, nalloc_extent_group_id group,
    nalloc_page_id anchor, nalloc_page_slot_status status) {
  return nalloc_extent_pool_try_release_extent(runtime->pool, extent_class,
                                               group, anchor)
             ? status
             : (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                         status.operation_status};
}

static bool nalloc_page_slot_request_pages(size_t size, uint32_t *page_count,
                                           size_t *span_bytes) {
  size_t aligned = 0U;
  if (page_count == NULL || span_bytes == NULL || size == 0U ||
      size > NALLOC_EXTENT_MAX_BYTES || size > UINT32_MAX ||
      !nalloc_size_try_align_up(size, NALLOC_EXTENT_PAGE_BYTES, &aligned) ||
      aligned / NALLOC_EXTENT_PAGE_BYTES == 0U ||
      aligned / NALLOC_EXTENT_PAGE_BYTES >
          NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX) {
    return false;
  }
  *page_count = (uint32_t)(aligned / NALLOC_EXTENT_PAGE_BYTES);
  *span_bytes = aligned;
  return true;
}

static bool
nalloc_page_slot_payload_suffix(const nalloc_page_slot_runtime *runtime,
                                nalloc_page_id anchor, uint32_t prior_pages,
                                uint32_t requested_pages, uintptr_t *address,
                                size_t *bytes) {
  size_t prior_bytes = 0U;
  size_t suffix_bytes = 0U;
  const uintptr_t payload =
      nalloc_geometry_page_address(&runtime->layout->geometry, anchor);
  return prior_pages < requested_pages && address != NULL && bytes != NULL &&
         nalloc_size_try_multiply((size_t)prior_pages, NALLOC_EXTENT_PAGE_BYTES,
                                  &prior_bytes) &&
         nalloc_size_try_multiply((size_t)(requested_pages - prior_pages),
                                  NALLOC_EXTENT_PAGE_BYTES, &suffix_bytes) &&
         nalloc_uintptr_try_add(payload, (uintptr_t)prior_bytes, address) &&
         (*bytes = suffix_bytes) != 0U;
}

// Advice inputs deliberately retain their address/size/compact flag types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static uint8_t
nalloc_page_slot_advise_payload(const nalloc_page_slot_runtime *runtime,
                                uintptr_t payload, size_t span_bytes,
                                uint8_t prior_flags, bool prefix_grew,
                                nalloc_page_backing_policy policy) {
  nalloc_vm_region interior = {0};
  uint8_t flags =
      prefix_grew
          ? 0U
          : (uint8_t)(prior_flags & NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED);
  if (policy == NALLOC_PAGE_BACKING_AVOID_HUGE &&
      (runtime->layout->vm_capabilities &
       (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) ==
          (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE) &&
      nalloc_vm_try_huge_page_range(
          payload, span_bytes, runtime->layout->huge_page_size, &interior) &&
      nalloc_vm_advise_huge(runtime->backend, interior.base, interior.bytes,
                            NALLOC_VM_HUGE_PAGE_AVOID) == NALLOC_VM_OK) {
    return 0U;
  }
  if (policy == NALLOC_PAGE_BACKING_PREFER_HUGE &&
      (flags == 0U || prefix_grew) &&
      (runtime->layout->vm_capabilities &
       (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) ==
          (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE) &&
      nalloc_vm_try_huge_page_range(
          payload, span_bytes, runtime->layout->huge_page_size, &interior) &&
      nalloc_vm_advise_huge(runtime->backend, interior.base, interior.bytes,
                            NALLOC_VM_HUGE_PAGE_PREFER) == NALLOC_VM_OK) {
    flags = (uint8_t)(flags | NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED);
  }
  return flags;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

typedef struct {
  nalloc_extent_head_record *head;
  nalloc_extent_head_stamp stamp;
  nalloc_extent_head_physical physical;
  bool releasable;
} nalloc_page_slot_claim;

static nalloc_page_slot_status nalloc_page_slot_claim_retained_extent(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_extent_class_id extent_class, nalloc_page_id anchor,
    uint32_t page_count, bool leave_initializing,
    nalloc_page_backing_policy backing_policy, nalloc_page_slot_claim *slot) {
  const size_t span_bytes =
      (size_t)page_count * (size_t)NALLOC_EXTENT_PAGE_BYTES;
  nalloc_extent_head_record *head = NULL;
  nalloc_metadata_transaction_result metadata = nalloc_extent_plane_prepare(
      runtime->layout, anchor, owner, runtime->backend, &head);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    if (slot != NULL) {
      slot->releasable =
          metadata.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
          metadata.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE;
    }
    return nalloc_page_slot_metadata_status(metadata);
  }
  metadata = nalloc_extent_descriptor_prepare(runtime->layout, runtime->backend,
                                              owner, anchor, page_count);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    if (slot != NULL) {
      slot->releasable =
          metadata.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
          metadata.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE;
    }
    return nalloc_page_slot_metadata_status(metadata);
  }

  nalloc_extent_head_physical prior = {0};
  nalloc_extent_head_stamp stamp = {0};
  const nalloc_extent_head_outcome begun =
      nalloc_extent_head_claim(head, extent_class, &prior, &stamp);
  if (begun != NALLOC_EXTENT_HEAD_OK) {
    if (slot != NULL) {
      slot->releasable = begun == NALLOC_EXTENT_HEAD_STATE_MISMATCH;
    }
    return (nalloc_page_slot_status){begun == NALLOC_EXTENT_HEAD_STATE_MISMATCH
                                         ? NALLOC_PAGE_SLOT_UNAVAILABLE
                                         : NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  if (!nalloc_extent_descriptor_try_free_prefix(
          runtime->layout, anchor, page_count, prior.committed_pages)) {
    (void)nalloc_extent_head_quarantine(head, stamp,
                                        NALLOC_EXTENT_HEAD_INITIALIZING);
    if (slot != NULL) {
      slot->releasable = false;
    }
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }

  if (prior.committed_pages < page_count) {
    uintptr_t suffix = 0U;
    size_t suffix_bytes = 0U;
    if (!nalloc_page_slot_payload_suffix(runtime, anchor, prior.committed_pages,
                                         page_count, &suffix, &suffix_bytes)) {
      (void)nalloc_extent_head_quarantine(head, stamp,
                                          NALLOC_EXTENT_HEAD_INITIALIZING);
      if (slot != NULL) {
        slot->releasable = false;
      }
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_INVALID_ARGUMENT};
    }
    const nalloc_vm_status committed =
        nalloc_vm_commit(runtime->backend, suffix, suffix_bytes);
    if (committed != NALLOC_VM_OK) {
      (void)nalloc_extent_descriptor_try_quarantine(runtime->layout, anchor,
                                                    page_count);
      (void)nalloc_extent_head_quarantine(head, stamp,
                                          NALLOC_EXTENT_HEAD_INITIALIZING);
      if (slot != NULL) {
        slot->releasable = false;
      }
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_FAILED, committed};
    }
  }
  if (!nalloc_extent_descriptor_try_mark_retained(runtime->layout, anchor,
                                                  page_count)) {
    (void)nalloc_extent_head_quarantine(head, stamp,
                                        NALLOC_EXTENT_HEAD_INITIALIZING);
    if (slot != NULL) {
      slot->releasable = false;
    }
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  const uintptr_t payload =
      nalloc_geometry_page_address(&runtime->layout->geometry, anchor);
  const uint8_t flags =
      (uint8_t)(NALLOC_EXTENT_HEAD_FLAG_COMMITTED |
                (prior.committed_pages == 0U ? NALLOC_EXTENT_HEAD_FLAG_ZEROED
                                             : 0U) |
                nalloc_page_slot_advise_payload(
                    runtime, payload, span_bytes, prior.flags,
                    prior.committed_pages < page_count, backing_policy));
  const nalloc_extent_head_physical physical = {
      .committed_pages = prior.committed_pages > page_count
                             ? prior.committed_pages
                             : page_count,
      .numa_node = 0U,
      .flags = flags,
      .reserved = 0U,
  };
  if (!leave_initializing &&
      nalloc_extent_head_abort_claim(head, stamp, physical) !=
          NALLOC_EXTENT_HEAD_OK) {
    (void)nalloc_extent_head_quarantine(head, stamp,
                                        NALLOC_EXTENT_HEAD_INITIALIZING);
    if (slot != NULL) {
      slot->releasable = false;
    }
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  if (slot != NULL) {
    *slot = (nalloc_page_slot_claim){
        .head = head,
        .stamp = stamp,
        .physical = physical,
        .releasable = !leave_initializing,
    };
  }
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

static bool nalloc_extent_group_extent_is_available(
    const nalloc_extent_class_snapshot *group, uint16_t extent) {
  return (group->available_words[extent / UINT16_C(64)] &
          (UINT64_C(1) << (extent % UINT16_C(64)))) != 0U;
}

static nalloc_page_container_policy *
nalloc_page_container_policy_record(const nalloc_page_slot_runtime *runtime,
                                    nalloc_page_id container) {
  const uintptr_t address =
      runtime->layout->bases[NALLOC_GEOMETRY_REGION_LOCAL] +
      (uintptr_t)(container.value + UINT32_C(2)) *
          NALLOC_GEOMETRY_LOCAL_RECORD_BYTES;
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_page_container_policy *)address;
}

static bool
nalloc_page_slot_reuse_tail_read(const nalloc_page_slot_runtime *runtime,
                                 const nalloc_page_slot_cursor *cursor,
                                 nalloc_page_container_policy **tail) {
  *tail = NULL;
  if (nalloc_slab_ref_is_exhausted(cursor->reuse_head)) {
    return nalloc_slab_ref_is_exhausted(cursor->reuse_tail);
  }
  if (nalloc_slab_ref_is_exhausted(cursor->reuse_tail)) {
    return false;
  }
  nalloc_page_container_policy *const policy =
      nalloc_page_container_policy_record(
          runtime, nalloc_slab_ref_page(cursor->reuse_tail));
  if (policy->linked != UINT8_C(1) ||
      !nalloc_slab_ref_is_exhausted(policy->next_reuse)) {
    return false;
  }
  *tail = policy;
  return true;
}

static nalloc_page_id nalloc_page_slot_segment_control(nalloc_page_id container,
                                                       uint16_t segment) {
  return nalloc_page_id_make(container.value +
                             ((uint32_t)segment << NALLOC_CHUNK_PAGE_SHIFT) +
                             UINT32_C(1));
}

static uint16_t nalloc_page_slot_container_segment_count(uint32_t page_count) {
  return (uint16_t)((page_count + NALLOC_CHUNK_PAGES - UINT32_C(1)) >>
                    NALLOC_CHUNK_PAGE_SHIFT);
}

// Compact page/count parameters retain the lifecycle vocabulary at each call.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static uint16_t
nalloc_page_slot_container_segment_pages(uint32_t container_pages,
                                         uint16_t segment) {
  const uint32_t consumed = (uint32_t)segment << NALLOC_CHUNK_PAGE_SHIFT;
  const uint32_t remaining = container_pages - consumed;
  return remaining < NALLOC_CHUNK_PAGES ? (uint16_t)remaining
                                        : (uint16_t)NALLOC_CHUNK_PAGES;
}

static bool
nalloc_page_slot_policy_is_canonical(const nalloc_page_slot_runtime *runtime,
                                     const nalloc_page_container_policy *policy,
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
nalloc_page_slot_container_is_empty(const nalloc_page_slot_runtime *runtime,
                                    const nalloc_page_container_policy *policy,
                                    nalloc_page_id container) {
  if (policy->shared != 0U) {
    return nalloc_page_container_is_empty(runtime->layout, container,
                                          policy->page_count);
  }
  return nalloc_page_descriptor_is_free(
      *nalloc_slot_range_descriptor_record(runtime->layout, container));
}

static bool
nalloc_page_slot_bind_cursor(const nalloc_page_slot_runtime *runtime,
                             const nalloc_page_container_policy *policy,
                             nalloc_page_id container, uint32_t request_pages,
                             size_t alignment, nalloc_slab_cursor *cursor) {
  if (policy->shared == 0U) {
    if (!nalloc_page_slot_container_is_empty(runtime, policy, container)) {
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

bool nalloc_page_slot_cursor_initialize(nalloc_page_slot_cursor *cursor) {
  if (cursor == NULL) {
    return false;
  }
  *cursor = (nalloc_page_slot_cursor){0};
  return true;
}

void nalloc_page_slot_coalesce_local_returns(
    const nalloc_geometry_layout *layout, nalloc_page_slot_cursor *cursor) {
  if (layout == NULL || cursor == NULL ||
      nalloc_slab_ref_is_exhausted(cursor->container) ||
      cursor->local_return_count == 0U) {
    return;
  }
  const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
  for (uint8_t merged = 0U; merged < NALLOC_PAGE_SLOT_LOCAL_COALESCE_LIMIT &&
                            cursor->local_return_count != 0U;
       ++merged) {
    const nalloc_page_id next = cursor->cursor.next_slot;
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
            NALLOC_PAGE_CONTAINER_PAGES - cursor->cursor.available_slots) {
      return;
    }
    local->returned_words[word] = returned & ~bit;
    nalloc_slot_range_descriptor_retire(layout, next);
    cursor->cursor.next_slot.value += page_count;
    cursor->cursor.available_slots += page_count;
    --cursor->local_return_count;
  }
}

static bool nalloc_page_slot_container_marker_read(
    const nalloc_page_slot_runtime *runtime, nalloc_page_id container,
    nalloc_extent_head_record **head, nalloc_extent_head_snapshot *snapshot,
    nalloc_extent_head_owned_fields *fields,
    nalloc_extent_partition_route *partition) {
  return head != NULL && snapshot != NULL && fields != NULL &&
         partition != NULL &&
         nalloc_extent_partition_try_classify(
             runtime->layout->geometry.profile,
             nalloc_geometry_chunk_id(container),
             partition) == NALLOC_EXTENT_PARTITION_CHUNK_EXTENT &&
         partition->chunk_offset == 0U &&
         nalloc_extent_plane_resolve(runtime->layout, container, head) &&
         nalloc_extent_head_snapshot_read(*head, snapshot) &&
         snapshot->state == NALLOC_EXTENT_HEAD_OWNED &&
         nalloc_extent_head_owned_fields_read(*head, *snapshot, fields) &&
         fields->extent_class.value == partition->extent_class.value;
}

bool nalloc_page_slot_cursor_is_canonical(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    const nalloc_page_slot_cursor *cursor) {
  if (!nalloc_page_slot_runtime_is_canonical(runtime) || cursor == NULL ||
      !nalloc_owner_token_is_valid(owner) ||
      cursor->local_return_count > NALLOC_PAGE_CONTAINER_PAGES ||
      nalloc_slab_ref_is_exhausted(cursor->reuse_head) !=
          nalloc_slab_ref_is_exhausted(cursor->reuse_tail)) {
    return false;
  }
  if (nalloc_slab_ref_is_exhausted(cursor->container)) {
    return cursor->cursor.available_slots == 0U &&
           cursor->local_return_count == 0U;
  }
  const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
  nalloc_extent_head_record *head = NULL;
  nalloc_extent_head_snapshot snapshot;
  nalloc_extent_head_owned_fields fields;
  nalloc_extent_partition_route partition;
  if (!nalloc_page_slot_container_marker_read(runtime, container, &head,
                                              &snapshot, &fields, &partition) ||
      !nalloc_owner_token_equal(fields.owner, owner)) {
    return false;
  }
  const nalloc_extent_class_record *const extent_class =
      nalloc_extent_class_record_for(fields.extent_class);
  const nalloc_page_container_policy *const policy =
      nalloc_page_container_policy_record(runtime, container);
  if (cursor->cursor.next_slot.value < container.value ||
      !nalloc_page_slot_policy_is_canonical(runtime, policy, container,
                                            extent_class->usable_pages)) {
    return false;
  }
  const uint32_t offset = cursor->cursor.next_slot.value - container.value;
  if (offset > policy->page_count || cursor->cursor.available_slots > offset) {
    return false;
  }
  (void)head;
  return policy->generation == snapshot.generation && policy->linked == 0U &&
         (policy->shared != 0U || cursor->local_return_count == 0U);
}

static bool nalloc_page_slot_restore_segments(
    const nalloc_page_slot_runtime *runtime, nalloc_page_id container,
    uint32_t container_pages, uint16_t published_count) {
  bool restored = true;
  for (uint16_t segment = 0U; segment < published_count; ++segment) {
    nalloc_slab_plane_records records;
    restored =
        nalloc_slab_plane_resolve(
            runtime->layout,
            nalloc_page_slot_segment_control(container, segment), &records) &&
        nalloc_slab_plane_restore(records) && restored;
  }
  (void)container_pages;
  return restored;
}

static nalloc_page_slot_status nalloc_page_slot_create_container(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_slot_cursor *cursor, size_t container_min_bytes,
    nalloc_page_backing_policy backing_policy, uint32_t requested_pages,
    size_t size, size_t alignment, bool bind_cursor) {
  const size_t minimum = container_min_bytes < NALLOC_PAGE_SLOT_CONTAINER_BYTES
                             ? NALLOC_PAGE_SLOT_CONTAINER_BYTES
                             : container_min_bytes;
  const size_t target = size < minimum ? minimum : size;
  nalloc_extent_class_id extent_class = nalloc_extent_class_id_invalid();
  if (!nalloc_extent_class_try_map(target, alignment, &extent_class)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_UNSUPPORTED_SIZE,
                                     NALLOC_VM_OK};
  }
  const nalloc_extent_class_record *const class_record =
      nalloc_extent_class_record_for(extent_class);
  const uint32_t extent_pages = class_record->usable_pages;
  const bool shared = extent_pages == NALLOC_PAGE_CONTAINER_PAGES;
  const uint32_t governed_pages = shared ? extent_pages : requested_pages;
  if (requested_pages > extent_pages ||
      (extent_pages < NALLOC_PAGE_CONTAINER_PAGES && !shared)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_UNSUPPORTED_SIZE,
                                     NALLOC_VM_OK};
  }

  uint16_t group_count = 0U;
  if (!nalloc_extent_partition_try_group_count(
          runtime->layout->geometry.profile, extent_class, &group_count) ||
      group_count == 0U) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  const uint32_t mixed = owner.value ^ (owner.value >> UINT32_C(16));
  const nalloc_extent_group_id start_group =
      nalloc_extent_group_id_make((uint16_t)(owner.value % group_count));
  const nalloc_extent_id start_extent = nalloc_extent_id_make(
      (uint16_t)(mixed % NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
  nalloc_extent_group_id group = nalloc_extent_group_id_invalid();
  nalloc_extent_id extent = nalloc_extent_id_invalid();
  nalloc_page_id container = nalloc_page_id_invalid();
  if (!nalloc_extent_pool_try_claim(runtime->pool, extent_class, start_group,
                                    start_extent, &group, &extent,
                                    &container)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_UNAVAILABLE,
                                     NALLOC_VM_OK};
  }
  (void)extent;

  nalloc_page_slot_claim claim = {0};
  nalloc_page_slot_status status = nalloc_page_slot_claim_retained_extent(
      runtime, owner, extent_class, container, governed_pages, true,
      backing_policy, &claim);
  if (status.outcome != NALLOC_PAGE_SLOT_OK) {
    return claim.releasable
               ? nalloc_page_slot_release_claim(runtime, extent_class, group,
                                                container, status)
               : status;
  }

  if (shared) {
    const nalloc_metadata_transaction_result metadata_transaction =
        nalloc_page_container_prepare(runtime->layout, runtime->backend, owner,
                                      container, governed_pages);
    if (metadata_transaction.outcome != NALLOC_METADATA_TRANSACTION_READY) {
      if (nalloc_extent_head_abort_claim(claim.head, claim.stamp,
                                         claim.physical) ==
          NALLOC_EXTENT_HEAD_OK) {
        return nalloc_page_slot_release_claim(
            runtime, extent_class, group, container,
            nalloc_page_slot_metadata_status(metadata_transaction));
      }
      (void)nalloc_extent_head_quarantine(claim.head, claim.stamp,
                                          NALLOC_EXTENT_HEAD_INITIALIZING);
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       metadata_transaction.operation_status};
    }
  }

  const uint16_t segment_count =
      nalloc_page_slot_container_segment_count(governed_pages);
  uint16_t published = 0U;
  for (uint16_t segment = 0U; segment < segment_count; ++segment) {
    const nalloc_page_id control =
        nalloc_page_slot_segment_control(container, segment);
    nalloc_slab_plane_records records;
    const nalloc_metadata_transaction_result metadata =
        nalloc_slab_plane_prepare(runtime->layout, runtime->backend, control,
                                  owner, &records);
    if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY ||
        !nalloc_slab_plane_publish(
            &runtime->layout->geometry, control, owner, claim.stamp.generation,
            nalloc_page_slot_container_segment_pages(governed_pages, segment),
            NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED, records)) {
      const bool restored = nalloc_page_slot_restore_segments(
          runtime, container, governed_pages, published);
      if (restored && nalloc_extent_head_abort_claim(claim.head, claim.stamp,
                                                     claim.physical) ==
                          NALLOC_EXTENT_HEAD_OK) {
        status = metadata.outcome == NALLOC_METADATA_TRANSACTION_READY
                     ? (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                                 NALLOC_VM_OK}
                     : nalloc_page_slot_metadata_status(metadata);
        return nalloc_page_slot_release_claim(runtime, extent_class, group,
                                              container, status);
      }
      (void)nalloc_extent_head_quarantine(claim.head, claim.stamp,
                                          NALLOC_EXTENT_HEAD_INITIALIZING);
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       metadata.operation_status};
    }
    ++published;
  }

  nalloc_page_container_policy *const policy =
      nalloc_page_container_policy_record(runtime, container);
  *policy = (nalloc_page_container_policy){0};
  policy->page_count = governed_pages;
  policy->generation = claim.stamp.generation;
  policy->shared = shared ? UINT8_C(1) : 0U;
  policy->slab_huge_advice_done =
      (claim.physical.flags & NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED) != 0U
          ? UINT8_C(1)
          : 0U;
  const nalloc_extent_head_owned_fields marker = {
      .owner = owner,
      .control = nalloc_page_slot_segment_control(container, 0U),
      .committed_pages = claim.physical.committed_pages,
      .numa_node = claim.physical.numa_node,
      .extent_class = extent_class,
      .flags = claim.physical.flags,
  };
  if (nalloc_extent_head_publish_owned(claim.head, claim.stamp, marker) !=
      NALLOC_EXTENT_HEAD_OK) {
    (void)nalloc_page_slot_restore_segments(runtime, container, governed_pages,
                                            published);
    *policy = (nalloc_page_container_policy){0};
    (void)nalloc_extent_head_quarantine(claim.head, claim.stamp,
                                        NALLOC_EXTENT_HEAD_INITIALIZING);
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }

  cursor->cursor = (nalloc_slab_cursor){0};
  cursor->local_return_count = 0U;
  if (bind_cursor &&
      !nalloc_page_slot_bind_cursor(runtime, policy, container, requested_pages,
                                    alignment, &cursor->cursor)) {
    (void)nalloc_extent_head_quarantine(claim.head, claim.stamp,
                                        NALLOC_EXTENT_HEAD_OWNED);
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  cursor->container = nalloc_slab_ref_from_page(container);
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

static bool
nalloc_page_slot_queue_container(const nalloc_page_slot_runtime *runtime,
                                 nalloc_page_slot_cursor *cursor,
                                 nalloc_page_container_policy *policy) {
  if (nalloc_slab_ref_is_exhausted(cursor->container) || policy == NULL ||
      policy->linked != 0U) {
    return false;
  }
  const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
  nalloc_extent_partition_route partition;
  if (nalloc_extent_partition_try_classify(runtime->layout->geometry.profile,
                                           nalloc_geometry_chunk_id(container),
                                           &partition) !=
          NALLOC_EXTENT_PARTITION_CHUNK_EXTENT ||
      partition.chunk_offset != 0U) {
    return false;
  }
  const uint32_t container_pages =
      nalloc_extent_class_record_for(partition.extent_class)->usable_pages;
  if (!nalloc_page_slot_policy_is_canonical(runtime, policy, container,
                                            container_pages)) {
    return false;
  }
  nalloc_page_container_policy *reuse_tail = NULL;
  if (!nalloc_page_slot_reuse_tail_read(runtime, cursor, &reuse_tail)) {
    return false;
  }
  if (policy->shared != 0U && cursor->cursor.available_slots != 0U) {
    const nalloc_page_range unused = {
        nalloc_page_id_make(cursor->cursor.next_slot.value -
                            cursor->cursor.available_slots),
        cursor->cursor.available_slots};
    if (!nalloc_page_container_return(runtime->layout, container,
                                      policy->page_count, unused)) {
      return false;
    }
  }
  policy->next_reuse = nalloc_slab_ref_exhausted();
  policy->linked = UINT8_C(1);
  if (reuse_tail == NULL) {
    cursor->reuse_head = cursor->container;
  } else {
    reuse_tail->next_reuse = cursor->container;
  }
  cursor->reuse_tail = cursor->container;
  cursor->cursor = (nalloc_slab_cursor){0};
  cursor->container = nalloc_slab_ref_exhausted();
  cursor->local_return_count = 0U;
  return true;
}

static nalloc_page_slot_status nalloc_page_slot_drain_container(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_id container, nalloc_page_container_policy *policy,
    nalloc_extent_head_record **marker_head,
    nalloc_extent_head_snapshot *marker_snapshot,
    nalloc_extent_head_owned_fields *marker_fields,
    nalloc_extent_partition_route *partition) {
  if (!nalloc_page_slot_container_marker_read(runtime, container, marker_head,
                                              marker_snapshot, marker_fields,
                                              partition) ||
      !nalloc_owner_token_equal(marker_fields->owner, owner) ||
      policy == NULL || policy->generation != marker_snapshot->generation) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  const uint32_t extent_pages =
      nalloc_extent_class_record_for(marker_fields->extent_class)->usable_pages;
  if (!nalloc_page_slot_policy_is_canonical(runtime, policy, container,
                                            extent_pages)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  const uint32_t container_pages = policy->page_count;
  const uint16_t segment_count =
      nalloc_page_slot_container_segment_count(container_pages);
  nalloc_page_range returned = {nalloc_page_id_invalid(), 0U};
  for (uint16_t segment = 0U; segment < segment_count; ++segment) {
    const nalloc_page_id segment_first = nalloc_page_id_make(
        container.value + ((uint32_t)segment << NALLOC_CHUNK_PAGE_SHIFT));
    const uint16_t segment_pages =
        nalloc_page_slot_container_segment_pages(container_pages, segment);
    const nalloc_slab_plane_records records = nalloc_slab_plane_records_at(
        runtime->layout, nalloc_page_slot_segment_control(container, segment));
    uint64_t returned_words[NALLOC_SLAB_WORDS];
    nalloc_slab_drain_summary summary;
    if (!nalloc_owner_token_equal(records.head->owner, owner) ||
        records.head->generation != marker_snapshot->generation ||
        records.head->slot_count != segment_pages ||
        !nalloc_slab_try_drain(records.local, records.remote, segment_pages,
                               returned_words, &summary) ||
        summary.overlap || summary.out_of_shape) {
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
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
          return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                           NALLOC_VM_OK};
        }
        if (policy->shared != 0U && returned.page_count != 0U &&
            first.value != returned.first.value + returned.page_count) {
          if (first.value < returned.first.value + returned.page_count ||
              !nalloc_page_container_return(runtime->layout, container,
                                            container_pages, returned)) {
            return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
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
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

static bool nalloc_page_slot_reuse_entry_read(
    const nalloc_page_slot_runtime *runtime,
    const nalloc_page_slot_cursor *cursor, nalloc_slab_ref reference,
    nalloc_slab_ref *next, nalloc_page_container_policy **policy,
    nalloc_page_container_policy **tail, bool *last) {
  if (nalloc_slab_ref_is_exhausted(reference) ||
      !nalloc_page_slot_reuse_tail_read(runtime, cursor, tail)) {
    return false;
  }
  *policy = nalloc_page_container_policy_record(
      runtime, nalloc_slab_ref_page(reference));
  *next = (*policy)->next_reuse;
  *last = reference.value == cursor->reuse_tail.value;
  return (*policy)->linked == UINT8_C(1) &&
         nalloc_slab_ref_is_exhausted(*next) == *last;
}

static void nalloc_page_slot_reuse_move_to_tail(
    nalloc_page_slot_cursor *cursor, nalloc_slab_ref reference,
    nalloc_slab_ref next, nalloc_page_container_policy *policy,
    nalloc_page_container_policy *prior, nalloc_page_container_policy *tail,
    bool last) {
  if (last) {
    return;
  }
  if (prior == NULL) {
    cursor->reuse_head = next;
  } else {
    prior->next_reuse = next;
  }
  policy->next_reuse = nalloc_slab_ref_exhausted();
  tail->next_reuse = reference;
  cursor->reuse_tail = reference;
}

static nalloc_page_slot_status
nalloc_page_slot_retire_container(const nalloc_page_slot_runtime *runtime,
                                  nalloc_page_id container,
                                  nalloc_page_container_policy *policy,
                                  nalloc_extent_head_record *marker_head,
                                  nalloc_extent_head_snapshot marker_snapshot,
                                  nalloc_extent_head_owned_fields marker,
                                  nalloc_extent_partition_route partition) {
  if (!nalloc_page_slot_container_is_empty(runtime, policy, container)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  nalloc_extent_head_owned_fields retiring;
  nalloc_extent_head_stamp stamp;
  if (marker_snapshot.state != NALLOC_EXTENT_HEAD_OWNED ||
      nalloc_extent_head_begin_retire_owned(marker_head, &retiring, &stamp) !=
          NALLOC_EXTENT_HEAD_OK ||
      retiring.control.value != marker.control.value ||
      retiring.extent_class.value != partition.extent_class.value) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  const uint32_t container_pages = policy->page_count;
  const uint16_t segment_count =
      nalloc_page_slot_container_segment_count(container_pages);
  if (!nalloc_page_slot_restore_segments(runtime, container, container_pages,
                                         segment_count)) {
    (void)nalloc_extent_head_quarantine(marker_head, stamp,
                                        NALLOC_EXTENT_HEAD_RETIRING);
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  const nalloc_extent_head_physical physical = {
      .committed_pages = retiring.committed_pages,
      .numa_node = retiring.numa_node,
      .flags =
          (uint8_t)(retiring.flags & (NALLOC_EXTENT_HEAD_FLAG_COMMITTED |
                                      NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED)),
      .reserved = 0U,
  };
  if (nalloc_extent_head_finish_retire(marker_head, stamp, physical) !=
      NALLOC_EXTENT_HEAD_OK) {
    (void)nalloc_extent_head_quarantine(marker_head, stamp,
                                        NALLOC_EXTENT_HEAD_RETIRING);
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  if (!nalloc_extent_pool_try_release_extent(
          runtime->pool, partition.extent_class, partition.group, container)) {
    (void)nalloc_extent_head_quarantine(marker_head, stamp,
                                        NALLOC_EXTENT_HEAD_AVAILABLE);
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  *policy = (nalloc_page_container_policy){0};
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

static void nalloc_page_slot_append_skipped(
    const nalloc_page_slot_runtime *runtime, nalloc_page_slot_cursor *cursor,
    const nalloc_slab_ref *skipped, uint8_t skipped_count) {
  if (skipped_count == 0U) {
    return;
  }
  for (uint8_t index = 0U; index < skipped_count; ++index) {
    nalloc_page_container_policy *const policy =
        nalloc_page_container_policy_record(
            runtime, nalloc_slab_ref_page(skipped[index]));
    policy->next_reuse = index + UINT8_C(1) < skipped_count
                             ? skipped[index + UINT8_C(1)]
                             : nalloc_slab_ref_exhausted();
    policy->linked = UINT8_C(1);
  }
  if (nalloc_slab_ref_is_exhausted(cursor->reuse_head)) {
    cursor->reuse_head = skipped[0];
  } else {
    nalloc_page_container_policy_record(
        runtime, nalloc_slab_ref_page(cursor->reuse_tail))
        ->next_reuse = skipped[0];
  }
  cursor->reuse_tail = skipped[skipped_count - UINT8_C(1)];
}

static bool nalloc_page_slot_reserve_slab_from_container(
    const nalloc_page_slot_runtime *runtime,
    const nalloc_page_container_policy *policy, nalloc_page_id container,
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

/* The owner has bound this shared container for fixed-slot slabs. Apply
 * the dense backing policy once, after retention chose the container and
 * before the first child slab is published. Advice is best-effort and does
 * not alter page ownership or allocation success. */
static void
nalloc_page_slot_advise_slab_container(const nalloc_page_slot_runtime *runtime,
                                       nalloc_page_container_policy *policy,
                                       nalloc_page_id container) {
  if (policy->slab_huge_advice_done != 0U) {
    return;
  }
  const uintptr_t payload =
      nalloc_geometry_page_address(&runtime->layout->geometry, container);
  (void)nalloc_page_slot_advise_payload(runtime, payload,
                                        NALLOC_PAGE_SLOT_CONTAINER_BYTES, 0U,
                                        false, NALLOC_PAGE_BACKING_PREFER_HUGE);
  policy->slab_huge_advice_done = UINT8_C(1);
}

typedef uint8_t nalloc_page_slot_request_kind;
#define NALLOC_PAGE_SLOT_REQUEST_RANGE UINT8_C(0)
#define NALLOC_PAGE_SLOT_REQUEST_SLAB UINT8_C(1)

static nalloc_page_slot_status nalloc_page_slot_try_reuse(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_slot_cursor *cursor, nalloc_page_slot_request_kind kind,
    uint32_t page_count, size_t alignment, nalloc_page_id *slab_first) {
  if (!nalloc_slab_ref_is_exhausted(cursor->container)) {
    const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
    nalloc_page_container_policy *const policy =
        nalloc_page_container_policy_record(runtime, container);
    if (kind == NALLOC_PAGE_SLOT_REQUEST_SLAB &&
        cursor->cursor.available_slots == 0U &&
        nalloc_page_slot_reserve_slab_from_container(
            runtime, policy, container, (uint16_t)page_count, slab_first)) {
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
    }
    if (!nalloc_page_slot_queue_container(runtime, cursor, policy)) {
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
  }

  nalloc_slab_ref skipped[NALLOC_PAGE_SLOT_REUSE_SCAN_BUDGET] = {{0U}};
  uint8_t skipped_count = 0U;
  for (uint8_t attempt = 0U; attempt < NALLOC_PAGE_SLOT_REUSE_SCAN_BUDGET &&
                             !nalloc_slab_ref_is_exhausted(cursor->reuse_head);
       ++attempt) {
    const nalloc_slab_ref reference = cursor->reuse_head;
    const nalloc_page_id container = nalloc_slab_ref_page(reference);
    nalloc_page_container_policy *const policy =
        nalloc_page_container_policy_record(runtime, container);
    if (policy->linked != UINT8_C(1)) {
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
    cursor->reuse_head = policy->next_reuse;
    if (nalloc_slab_ref_is_exhausted(cursor->reuse_head)) {
      cursor->reuse_tail = nalloc_slab_ref_exhausted();
    }
    policy->next_reuse = nalloc_slab_ref_exhausted();
    policy->linked = 0U;

    nalloc_extent_head_record *marker_head = NULL;
    nalloc_extent_head_snapshot marker_snapshot;
    nalloc_extent_head_owned_fields marker;
    nalloc_extent_partition_route partition;
    nalloc_page_slot_status status = nalloc_page_slot_drain_container(
        runtime, owner, container, policy, &marker_head, &marker_snapshot,
        &marker, &partition);
    if (status.outcome != NALLOC_PAGE_SLOT_OK) {
      return status;
    }
    nalloc_slab_cursor slot_cursor = {0};
    const bool reserved =
        kind == NALLOC_PAGE_SLOT_REQUEST_SLAB
            ? nalloc_page_slot_reserve_slab_from_container(
                  runtime, policy, container, (uint16_t)page_count, slab_first)
            : nalloc_page_slot_bind_cursor(runtime, policy, container,
                                           page_count, alignment, &slot_cursor);
    if (reserved) {
      cursor->container = reference;
      cursor->cursor = kind == NALLOC_PAGE_SLOT_REQUEST_SLAB
                           ? (nalloc_slab_cursor){container, 0U}
                           : slot_cursor;
      cursor->local_return_count = 0U;
      nalloc_page_slot_append_skipped(runtime, cursor, skipped, skipped_count);
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
    }
    if (kind == NALLOC_PAGE_SLOT_REQUEST_RANGE &&
        nalloc_page_slot_container_is_empty(runtime, policy, container)) {
      status = nalloc_page_slot_retire_container(runtime, container, policy,
                                                 marker_head, marker_snapshot,
                                                 marker, partition);
      if (status.outcome != NALLOC_PAGE_SLOT_OK) {
        return status;
      }
    } else {
      skipped[skipped_count++] = reference;
    }
  }
  nalloc_page_slot_append_skipped(runtime, cursor, skipped, skipped_count);
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_UNAVAILABLE, NALLOC_VM_OK};
}

nalloc_page_slot_status
nalloc_page_slot_reserve_slab(const nalloc_page_slot_runtime *runtime,
                              nalloc_owner_token owner,
                              nalloc_page_slot_cursor *cursor,
                              uint16_t page_count, nalloc_page_id *first) {
  if (!nalloc_page_slot_runtime_is_canonical(runtime) || cursor == NULL ||
      first == NULL || !nalloc_owner_token_is_valid(owner) ||
      page_count == 0U || page_count > NALLOC_CHUNK_PAGES) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  const nalloc_page_slot_status reuse_status = nalloc_page_slot_try_reuse(
      runtime, owner, cursor, NALLOC_PAGE_SLOT_REQUEST_SLAB, page_count,
      runtime->layout->page_size, first);
  if (reuse_status.outcome == NALLOC_PAGE_SLOT_OK) {
    const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
    nalloc_page_slot_advise_slab_container(
        runtime, nalloc_page_container_policy_record(runtime, container),
        container);
    return reuse_status;
  }
  if (reuse_status.outcome != NALLOC_PAGE_SLOT_UNAVAILABLE) {
    return reuse_status;
  }

  const size_t size = (size_t)page_count * runtime->layout->page_size;
  nalloc_page_slot_status activated = nalloc_page_slot_create_container(
      runtime, owner, cursor, NALLOC_PAGE_SLOT_CONTAINER_BYTES,
      NALLOC_PAGE_BACKING_PREFER_HUGE, page_count, size,
      runtime->layout->page_size, false);
  if (activated.outcome != NALLOC_PAGE_SLOT_OK) {
    return activated;
  }
  const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
  nalloc_page_container_policy *const policy =
      nalloc_page_container_policy_record(runtime, container);
  if (!nalloc_page_slot_reserve_slab_from_container(runtime, policy, container,
                                                    page_count, first)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  nalloc_page_slot_advise_slab_container(runtime, policy, container);
  cursor->cursor = (nalloc_slab_cursor){container, 0U};
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

bool nalloc_page_slot_return_slab(const nalloc_page_slot_runtime *runtime,
                                  nalloc_page_id first, uint16_t page_count) {
  nalloc_extent_partition_route route;
  if (!nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_page_id_is_valid(first) || page_count == 0U ||
      page_count > NALLOC_CHUNK_PAGES ||
      nalloc_extent_partition_try_classify(
          runtime->layout->geometry.profile, nalloc_geometry_chunk_id(first),
          &route) != NALLOC_EXTENT_PARTITION_CHUNK_EXTENT ||
      nalloc_extent_class_record_for(route.extent_class)->usable_pages !=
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

nalloc_page_slot_status nalloc_page_slot_reclaim_empty_containers(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_slot_cursor *cursor, uint8_t container_limit,
    uint32_t page_limit, bool preserve_one, uint32_t *reclaimed_pages) {
  if (!nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(owner) || cursor == NULL ||
      container_limit == 0U ||
      container_limit > NALLOC_PAGE_SLOT_REUSE_SCAN_BUDGET ||
      page_limit == 0U ||
      page_limit > NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX ||
      reclaimed_pages == NULL) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }

  uint32_t drained_pages = 0U;
  uint32_t reclaimed = 0U;
  if (!nalloc_slab_ref_is_exhausted(cursor->container)) {
    const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
    if (!nalloc_page_slot_queue_container(
            runtime, cursor,
            nalloc_page_container_policy_record(runtime, container))) {
      *reclaimed_pages = 0U;
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
  } else {
    nalloc_page_container_policy *tail = NULL;
    if (!nalloc_page_slot_reuse_tail_read(runtime, cursor, &tail)) {
      *reclaimed_pages = 0U;
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
  }

  nalloc_slab_ref prior_reference = nalloc_slab_ref_exhausted();
  nalloc_slab_ref reference = cursor->reuse_head;
  nalloc_page_container_policy *prior = NULL;
  bool preserved = false;
  for (uint8_t inspected = 0U;
       inspected < container_limit && !nalloc_slab_ref_is_exhausted(reference);
       ++inspected) {
    nalloc_slab_ref next = nalloc_slab_ref_exhausted();
    nalloc_page_container_policy *policy = NULL;
    nalloc_page_container_policy *tail = NULL;
    bool last = false;
    if (!nalloc_page_slot_reuse_entry_read(runtime, cursor, reference, &next,
                                           &policy, &tail, &last)) {
      *reclaimed_pages = reclaimed;
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }

    const nalloc_page_id container = nalloc_slab_ref_page(reference);
    nalloc_extent_head_record *marker_head = NULL;
    nalloc_extent_head_snapshot marker_snapshot;
    nalloc_extent_head_owned_fields marker;
    nalloc_extent_partition_route partition;
    if (!nalloc_page_slot_container_marker_read(runtime, container,
                                                &marker_head, &marker_snapshot,
                                                &marker, &partition) ||
        !nalloc_owner_token_equal(marker.owner, owner) ||
        policy->generation != marker_snapshot.generation) {
      *reclaimed_pages = reclaimed;
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
    const uint32_t container_pages = policy->page_count;
    const bool sparse_vma =
        (marker.flags & NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED) == 0U;
    if (preserve_one && !preserved && (sparse_vma || last)) {
      if (!nalloc_page_slot_container_is_empty(runtime, policy, container) &&
          container_pages <= page_limit - drained_pages) {
        const nalloc_page_slot_status status = nalloc_page_slot_drain_container(
            runtime, owner, container, policy, &marker_head, &marker_snapshot,
            &marker, &partition);
        if (status.outcome != NALLOC_PAGE_SLOT_OK) {
          *reclaimed_pages = reclaimed;
          return status;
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
      nalloc_page_slot_reuse_move_to_tail(cursor, reference, next, policy,
                                          prior, tail, last);
      reference = next;
      continue;
    }

    nalloc_page_slot_status status = nalloc_page_slot_drain_container(
        runtime, owner, container, policy, &marker_head, &marker_snapshot,
        &marker, &partition);
    if (status.outcome != NALLOC_PAGE_SLOT_OK) {
      *reclaimed_pages = reclaimed;
      return status;
    }
    drained_pages += container_pages;
    if (!nalloc_page_slot_container_is_empty(runtime, policy, container)) {
      nalloc_page_slot_reuse_move_to_tail(cursor, reference, next, policy,
                                          prior, tail, last);
      reference = next;
      continue;
    }

    status = nalloc_page_slot_retire_container(runtime, container, policy,
                                               marker_head, marker_snapshot,
                                               marker, partition);
    if (status.outcome != NALLOC_PAGE_SLOT_OK) {
      *reclaimed_pages = reclaimed;
      return status;
    }
    if (prior == NULL) {
      cursor->reuse_head = next;
    } else {
      prior->next_reuse = next;
    }
    if (last) {
      cursor->reuse_tail = prior_reference;
    }
    reference = next;

    uint32_t extent_pages = 0U;
    status = nalloc_page_slot_reclaim_extent(
        runtime, container, page_limit - reclaimed, &extent_pages);
    if (status.outcome == NALLOC_PAGE_SLOT_UNAVAILABLE ||
        status.outcome == NALLOC_PAGE_SLOT_RETRYABLE) {
      continue;
    }
    if (status.outcome != NALLOC_PAGE_SLOT_OK || extent_pages == 0U ||
        extent_pages > page_limit - reclaimed) {
      *reclaimed_pages = reclaimed;
      return status.outcome == NALLOC_PAGE_SLOT_OK
                 ? (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                             NALLOC_VM_OK}
                 : status;
    }
    reclaimed += extent_pages;
  }
  *reclaimed_pages = reclaimed;
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

nalloc_page_slot_status nalloc_page_slot_transition(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_slot_cursor *cursor, size_t container_min_bytes,
    nalloc_page_backing_policy backing_policy, uint32_t page_count, size_t size,
    size_t alignment, uintptr_t *address) {
  uint32_t request_pages = 0U;
  size_t span_bytes = 0U;
  if (!nalloc_page_slot_runtime_is_canonical(runtime) || cursor == NULL ||
      address == NULL || !nalloc_owner_token_is_valid(owner) ||
      container_min_bytes == 0U ||
      container_min_bytes > NALLOC_EXTENT_MAX_BYTES ||
      backing_policy > NALLOC_PAGE_BACKING_AVOID_HUGE ||
      !nalloc_size_is_power_of_two(alignment) ||
      !nalloc_page_slot_request_pages(size, &request_pages, &span_bytes) ||
      request_pages != page_count) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  (void)span_bytes;

  const nalloc_page_slot_status reuse_status = nalloc_page_slot_try_reuse(
      runtime, owner, cursor, NALLOC_PAGE_SLOT_REQUEST_RANGE, page_count,
      alignment, NULL);
  if (reuse_status.outcome == NALLOC_PAGE_SLOT_OK) {
    if (!nalloc_page_slot_allocate(runtime, cursor, page_count, size, alignment,
                                   address)) {
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
    return reuse_status;
  }
  if (reuse_status.outcome != NALLOC_PAGE_SLOT_UNAVAILABLE) {
    return reuse_status;
  }

  nalloc_page_slot_status activated = nalloc_page_slot_create_container(
      runtime, owner, cursor, container_min_bytes, backing_policy, page_count,
      size, alignment, true);
  if (activated.outcome != NALLOC_PAGE_SLOT_OK) {
    return activated;
  }
  if (!nalloc_page_slot_allocate(runtime, cursor, page_count, size, alignment,
                                 address)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_page_slot_status
nalloc_page_slot_try_deallocate(const nalloc_page_slot_runtime *runtime,
                                nalloc_owner_token owner, uintptr_t address) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor;
  uintptr_t expected = 0U;
  if (!nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(owner) ||
      !nalloc_geometry_try_page_id(&runtime->layout->geometry, address,
                                   &page) ||
      !nalloc_geometry_try_page_address(&runtime->layout->geometry, page,
                                        &expected) ||
      expected != address ||
      !nalloc_slot_range_descriptor_resolve(runtime->layout, page,
                                            &descriptor)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  nalloc_extent_partition_route partition;
  if (nalloc_extent_partition_try_classify(
          runtime->layout->geometry.profile, nalloc_geometry_chunk_id(page),
          &partition) != NALLOC_EXTENT_PARTITION_CHUNK_EXTENT) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(page);
  const nalloc_page_id control = nalloc_page_id_make(
      (chunk.value << NALLOC_CHUNK_PAGE_SHIFT) + UINT32_C(1));
  nalloc_slab_plane_records records;
  const uint16_t start_slot = nalloc_geometry_page_in_chunk(page).value;
  if (!nalloc_slab_plane_resolve(runtime->layout, control, &records) ||
      start_slot >= records.head->slot_count) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  const bool local = nalloc_owner_token_equal(records.head->owner, owner);
  const bool returned =
      local ? nalloc_slab_try_return_local(records.local,
                                           records.head->slot_count, start_slot)
            : nalloc_slab_try_return_remote(
                  records.remote, records.head->slot_count, start_slot);
  return (nalloc_page_slot_status){
      returned ? NALLOC_PAGE_SLOT_OK : NALLOC_PAGE_SLOT_INVALID,
      returned ? NALLOC_VM_OK : NALLOC_VM_INVALID_ARGUMENT};
}

nalloc_page_slot_status
nalloc_page_slot_reclaim_extent(const nalloc_page_slot_runtime *runtime,
                                nalloc_page_id anchor, uint32_t page_limit,
                                uint32_t *reclaimed_pages) {
  nalloc_extent_partition_route partition;
  if (!nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_page_id_is_valid(anchor) || page_limit == 0U ||
      reclaimed_pages == NULL ||
      nalloc_geometry_page_in_chunk(anchor).value != 0U ||
      nalloc_extent_partition_try_classify(
          runtime->layout->geometry.profile, nalloc_geometry_chunk_id(anchor),
          &partition) != NALLOC_EXTENT_PARTITION_CHUNK_EXTENT ||
      partition.chunk_offset != 0U) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }

  nalloc_page_id claimed = nalloc_page_id_invalid();
  if (!nalloc_extent_pool_try_claim_extent(
          runtime->pool, partition.extent_class, partition.group,
          partition.extent, &claimed)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_UNAVAILABLE,
                                     NALLOC_VM_OK};
  }
  if (claimed.value != anchor.value) {
    return nalloc_page_slot_release_claim(
        runtime, partition.extent_class, partition.group, claimed,
        (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED, NALLOC_VM_OK});
  }

  nalloc_extent_head_record *head = NULL;
  if (!nalloc_extent_plane_resolve(runtime->layout, anchor, &head)) {
    return nalloc_page_slot_release_claim(
        runtime, partition.extent_class, partition.group, anchor,
        (nalloc_page_slot_status){NALLOC_PAGE_SLOT_UNAVAILABLE, NALLOC_VM_OK});
  }

  /* The exact pool acquire observes prior retirement and excludes conforming
   * claim, so AVAILABLE physical fields are stable through the head CAS.
   */
  nalloc_extent_head_snapshot snapshot;
  nalloc_extent_head_physical observed;
  if (!nalloc_extent_head_snapshot_read(head, &snapshot)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  if (snapshot.state == NALLOC_EXTENT_HEAD_UNINITIALIZED) {
    return nalloc_page_slot_release_claim(
        runtime, partition.extent_class, partition.group, anchor,
        (nalloc_page_slot_status){NALLOC_PAGE_SLOT_UNAVAILABLE, NALLOC_VM_OK});
  }
  if (snapshot.state != NALLOC_EXTENT_HEAD_AVAILABLE ||
      !nalloc_extent_head_physical_read(head, snapshot, &observed) ||
      head->extent_class.value != partition.extent_class.value) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  if (observed.committed_pages == 0U || observed.committed_pages > page_limit) {
    return nalloc_page_slot_release_claim(
        runtime, partition.extent_class, partition.group, anchor,
        (nalloc_page_slot_status){NALLOC_PAGE_SLOT_UNAVAILABLE, NALLOC_VM_OK});
  }

  nalloc_extent_head_physical physical = {0};
  nalloc_extent_head_stamp stamp = {0};
  const nalloc_extent_head_outcome begun =
      nalloc_extent_head_claim(head, partition.extent_class, &physical, &stamp);
  if (begun != NALLOC_EXTENT_HEAD_OK) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }

  const uint32_t extent_pages =
      nalloc_extent_class_record_for(partition.extent_class)->usable_pages;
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
      !nalloc_extent_descriptor_try_free_prefix(
          runtime->layout, anchor, extent_pages, physical.committed_pages)) {
    (void)nalloc_extent_descriptor_try_quarantine(runtime->layout, anchor,
                                                  extent_pages);
    (void)nalloc_extent_head_quarantine(head, stamp,
                                        NALLOC_EXTENT_HEAD_INITIALIZING);
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }

  const nalloc_vm_status decommitted =
      nalloc_vm_decommit(runtime->backend, payload, bytes);
  if (decommitted != NALLOC_VM_OK) {
    (void)nalloc_extent_descriptor_abort_decommit(
        runtime->layout, anchor, extent_pages, physical.committed_pages);
    (void)nalloc_extent_head_quarantine(head, stamp,
                                        NALLOC_EXTENT_HEAD_INITIALIZING);
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED, decommitted};
  }
  /* Reuse the existing INITIALIZING -> AVAILABLE physical publisher. */
  const nalloc_extent_head_physical empty_physical = {0U, 0U, 0U, 0U};
  if (!nalloc_extent_descriptor_finish_decommit(
          runtime->layout, anchor, extent_pages, physical.committed_pages) ||
      nalloc_extent_head_abort_claim(head, stamp, empty_physical) !=
          NALLOC_EXTENT_HEAD_OK) {
    (void)nalloc_extent_descriptor_abort_decommit(
        runtime->layout, anchor, extent_pages, physical.committed_pages);
    (void)nalloc_extent_head_quarantine(head, stamp,
                                        NALLOC_EXTENT_HEAD_INITIALIZING);
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  if (!nalloc_extent_pool_try_release_extent(
          runtime->pool, partition.extent_class, partition.group, anchor)) {
    nalloc_page_id reclaimed = nalloc_page_id_invalid();
    if (nalloc_extent_pool_try_claim_extent(
            runtime->pool, partition.extent_class, partition.group,
            partition.extent, &reclaimed) &&
        reclaimed.value == anchor.value) {
      (void)nalloc_extent_descriptor_try_quarantine(runtime->layout, anchor,
                                                    extent_pages);
      (void)nalloc_extent_head_quarantine(head, stamp,
                                          NALLOC_EXTENT_HEAD_AVAILABLE);
    }
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }
  *reclaimed_pages = physical.committed_pages;
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

bool nalloc_page_slot_usable_size(const nalloc_page_slot_runtime *runtime,
                                  uintptr_t address, size_t *usable_size) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor;
  uintptr_t expected = 0U;
  nalloc_extent_partition_route partition;
  size_t bytes = 0U;
  if (usable_size == NULL || !nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_geometry_try_page_id(&runtime->layout->geometry, address,
                                   &page) ||
      !nalloc_geometry_try_page_address(&runtime->layout->geometry, page,
                                        &expected) ||
      expected != address ||
      !nalloc_slot_range_descriptor_resolve(runtime->layout, page,
                                            &descriptor) ||
      nalloc_extent_partition_try_classify(
          runtime->layout->geometry.profile, nalloc_geometry_chunk_id(page),
          &partition) != NALLOC_EXTENT_PARTITION_CHUNK_EXTENT ||
      !nalloc_size_try_multiply(
          nalloc_page_descriptor_slot_range_slot_count(descriptor),
          runtime->layout->page_size, &bytes)) {
    return false;
  }
  *usable_size = bytes;
  return true;
}

static bool nalloc_page_slot_reuse_chain_is_canonical(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_slab_ref first, nalloc_slab_ref tail) {
  nalloc_slab_ref cursor = first;
  nalloc_slab_ref last = nalloc_slab_ref_exhausted();
  for (uint32_t visited = 0U; visited < NALLOC_PAGE_CONTAINER_REUSE_CAPACITY &&
                              !nalloc_slab_ref_is_exhausted(cursor);
       ++visited) {
    const nalloc_page_id container = nalloc_slab_ref_page(cursor);
    nalloc_extent_head_record *marker_head = NULL;
    nalloc_extent_head_snapshot marker_snapshot;
    nalloc_extent_head_owned_fields marker;
    nalloc_extent_partition_route partition;
    if (!nalloc_page_slot_container_marker_read(runtime, container,
                                                &marker_head, &marker_snapshot,
                                                &marker, &partition) ||
        !nalloc_owner_token_equal(marker.owner, owner)) {
      return false;
    }
    const nalloc_page_container_policy *const policy =
        nalloc_page_container_policy_record(runtime, container);
    if (policy->generation != marker_snapshot.generation ||
        policy->linked != UINT8_C(1) ||
        !nalloc_page_slot_policy_is_canonical(
            runtime, policy, container,
            nalloc_extent_class_record_for(marker.extent_class)
                ->usable_pages)) {
      return false;
    }
    last = cursor;
    cursor = policy->next_reuse;
    (void)marker_head;
    (void)partition;
  }
  return nalloc_slab_ref_is_exhausted(cursor) &&
         (nalloc_slab_ref_is_exhausted(first)
              ? nalloc_slab_ref_is_exhausted(tail)
              : last.value == tail.value);
}

nalloc_page_slot_status nalloc_page_slot_reconcile_owner(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_slot_cursor *cursor, bool *has_live) {
  if (!nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(owner) || cursor == NULL ||
      has_live == NULL) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  if (!nalloc_slab_ref_is_exhausted(cursor->container)) {
    const nalloc_page_id container = nalloc_slab_ref_page(cursor->container);
    if (!nalloc_page_slot_queue_container(
            runtime, cursor,
            nalloc_page_container_policy_record(runtime, container))) {
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
  }
  if (!nalloc_page_slot_reuse_chain_is_canonical(
          runtime, owner, cursor->reuse_head, cursor->reuse_tail)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
  }

  bool live = false;
  nalloc_slab_ref prior = nalloc_slab_ref_exhausted();
  nalloc_slab_ref chain_ref = cursor->reuse_head;
  while (!nalloc_slab_ref_is_exhausted(chain_ref)) {
    const nalloc_page_id container = nalloc_slab_ref_page(chain_ref);
    nalloc_page_container_policy *const policy =
        nalloc_page_container_policy_record(runtime, container);
    const nalloc_slab_ref next = policy->next_reuse;
    nalloc_extent_head_record *marker_head = NULL;
    nalloc_extent_head_snapshot marker_snapshot;
    nalloc_extent_head_owned_fields marker;
    nalloc_extent_partition_route partition;
    nalloc_page_slot_status status = nalloc_page_slot_drain_container(
        runtime, owner, container, policy, &marker_head, &marker_snapshot,
        &marker, &partition);
    if (status.outcome != NALLOC_PAGE_SLOT_OK) {
      return status;
    }
    if (!nalloc_page_slot_container_is_empty(runtime, policy, container)) {
      live = true;
      prior = chain_ref;
      chain_ref = next;
      continue;
    }
    status = nalloc_page_slot_retire_container(runtime, container, policy,
                                               marker_head, marker_snapshot,
                                               marker, partition);
    if (status.outcome != NALLOC_PAGE_SLOT_OK) {
      return status;
    }
    if (nalloc_slab_ref_is_exhausted(prior)) {
      cursor->reuse_head = next;
    } else {
      nalloc_page_container_policy_record(runtime, nalloc_slab_ref_page(prior))
          ->next_reuse = next;
    }
    if (nalloc_slab_ref_is_exhausted(next)) {
      cursor->reuse_tail = prior;
    }
    chain_ref = next;
  }
  *has_live = live;
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

static nalloc_page_slot_status nalloc_page_slot_reconcile_abandoned_slabs(
    const nalloc_page_slot_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_id container, const nalloc_page_container_policy *policy) {
  if (policy->shared == 0U) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
  }
  nalloc_page_arena empty_arena;
  if (!nalloc_page_arena_initialize(&empty_arena, owner)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                     NALLOC_VM_OK};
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
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
    if (snapshot.available == nalloc_size_class_slot_count(record) &&
        snapshot.remote_pending == 0U &&
        !nalloc_small_slab_retire_empty(&empty_arena, runtime->layout,
                                        size_class, page)) {
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
    offset += record->slab_pages;
  }
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}

nalloc_page_slot_status
nalloc_page_slot_reconcile_abandoned(const nalloc_page_slot_runtime *runtime,
                                     nalloc_owner_token owner, bool *has_live) {
  nalloc_extent_pool_components components;
  if (!nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_owner_token_is_valid(owner) || has_live == NULL ||
      !nalloc_extent_pool_resolve(runtime->pool, &components)) {
    return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  bool live = false;
  for (uint16_t group_index = 0U; group_index < components.group_count;
       ++group_index) {
    nalloc_extent_class_snapshot group;
    if (!nalloc_extent_class_group_snapshot_read(
            &components.groups[group_index], &group)) {
      return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_QUARANTINED,
                                       NALLOC_VM_OK};
    }
    const uint32_t stride_pages = (uint32_t)group.stride_chunks
                                  << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t base_page = group.first_chunk.value
                               << NALLOC_CHUNK_PAGE_SHIFT;
    for (uint16_t extent = 0U; extent < group.extent_count; ++extent) {
      if (nalloc_extent_group_extent_is_available(&group, extent)) {
        continue;
      }
      const nalloc_page_id container =
          nalloc_page_id_make(base_page + (uint32_t)extent * stride_pages);
      nalloc_extent_head_record *marker_head = NULL;
      nalloc_extent_head_snapshot marker_snapshot;
      nalloc_extent_head_owned_fields marker;
      nalloc_extent_partition_route partition;
      if (!nalloc_page_slot_container_marker_read(
              runtime, container, &marker_head, &marker_snapshot, &marker,
              &partition) ||
          !nalloc_owner_token_equal(marker.owner, owner)) {
        continue;
      }
      nalloc_page_container_policy *const policy =
          nalloc_page_container_policy_record(runtime, container);
      policy->linked = 0U;
      policy->next_reuse = nalloc_slab_ref_exhausted();
      nalloc_page_slot_status status = nalloc_page_slot_drain_container(
          runtime, owner, container, policy, &marker_head, &marker_snapshot,
          &marker, &partition);
      if (status.outcome != NALLOC_PAGE_SLOT_OK) {
        return status;
      }
      status = nalloc_page_slot_reconcile_abandoned_slabs(runtime, owner,
                                                          container, policy);
      if (status.outcome != NALLOC_PAGE_SLOT_OK) {
        return status;
      }
      if (nalloc_page_slot_container_is_empty(runtime, policy, container)) {
        status = nalloc_page_slot_retire_container(runtime, container, policy,
                                                   marker_head, marker_snapshot,
                                                   marker, partition);
        if (status.outcome != NALLOC_PAGE_SLOT_OK) {
          return status;
        }
      } else {
        live = true;
      }
    }
  }
  *has_live = live;
  return (nalloc_page_slot_status){NALLOC_PAGE_SLOT_OK, NALLOC_VM_OK};
}
