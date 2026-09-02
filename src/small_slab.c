#include "nalloc/internal/small_slab.h"

#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/extent_class.h"
#include "nalloc/internal/extent_partition.h"
#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/page_container.h"

static nalloc_small_slab_result
nalloc_small_slab_metadata_result(nalloc_metadata_transaction_result result) {
  switch (result.outcome) {
  case NALLOC_METADATA_TRANSACTION_SKIPPED:
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_SKIPPED,
                                      result.operation_status};
  case NALLOC_METADATA_TRANSACTION_RETRYABLE:
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_RETRYABLE,
                                      result.operation_status};
  case NALLOC_METADATA_TRANSACTION_QUARANTINED:
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                      result.operation_status};
  default:
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID,
                                      result.operation_status};
  }
}

static nalloc_small_slab_result
nalloc_small_slab_arena_result(nalloc_page_arena_result result) {
  static const nalloc_small_slab_outcome outcomes[] = {
      NALLOC_SMALL_SLAB_OK,          NALLOC_SMALL_SLAB_QUARANTINED,
      NALLOC_SMALL_SLAB_QUARANTINED, NALLOC_SMALL_SLAB_SKIPPED,
      NALLOC_SMALL_SLAB_RETRYABLE,   NALLOC_SMALL_SLAB_QUARANTINED,
      NALLOC_SMALL_SLAB_QUARANTINED,
  };
  _Static_assert(sizeof(outcomes) == NALLOC_PAGE_ARENA_INVALID + UINT8_C(1),
                 "slab arena outcome table covers every internal result");
  return (nalloc_small_slab_result){outcomes[result.outcome],
                                    result.operation_status};
}

static bool nalloc_small_slab_page_geometry_is_supported(
    const nalloc_geometry_layout *layout) {
  return layout != NULL && layout->page_size == NALLOC_SIZE_CLASS_PAGE_BYTES &&
         layout->geometry.page_shift == NALLOC_SIZE_CLASS_PAGE_SHIFT;
}

nalloc_small_slab_result nalloc_small_slab_create_reserved(
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_owner_token owner, nalloc_class_id size_class,
    nalloc_page_id anchor) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  if (!nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_vm_backend_is_complete(backend) ||
      !nalloc_owner_token_is_valid(owner) || size_record == NULL ||
      !nalloc_page_id_is_valid(anchor) ||
      size_record->slab_pages >
          NALLOC_CHUNK_PAGES - nalloc_geometry_page_in_chunk(anchor).value) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID,
                                      NALLOC_VM_INVALID_ARGUMENT};
  }
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (!nalloc_page_descriptor_make_slab(
          (nalloc_small_slab_descriptor_fields){
              .owner = owner,
              .anchor = nalloc_geometry_page_in_chunk(anchor),
              .size_class = size_class,
              .shape_id = nalloc_size_class_shape_id(size_class),
              .flags = NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED,
          },
          &descriptor)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID,
                                      NALLOC_VM_INVALID_ARGUMENT};
  }
  nalloc_bitmap_plane_records records;
  nalloc_metadata_transaction_result metadata =
      nalloc_bitmap_plane_prepare(layout, anchor, owner, backend, &records);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return nalloc_small_slab_metadata_result(metadata);
  }
  if (!nalloc_local_bitmap_initialize(
          records.local, nalloc_size_class_slot_count(size_record), true)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                      NALLOC_VM_OK};
  }
  nalloc_remote_bitmap_initialize(records.remote);

  metadata = nalloc_descriptor_span_prepare(layout, backend, owner, anchor,
                                            size_record->slab_pages);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return nalloc_small_slab_metadata_result(metadata);
  }
  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_FRESH;
  if (!nalloc_descriptor_span_try_free_state(layout, anchor,
                                             size_record->slab_pages, &state)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                      NALLOC_VM_OK};
  }
  if (state != NALLOC_DESCRIPTOR_SPAN_RETAINED) {
    const nalloc_vm_status committed = nalloc_vm_commit(
        backend, nalloc_geometry_page_address(&layout->geometry, anchor),
        (size_t)size_record->slab_pages * layout->page_size);
    if (committed != NALLOC_VM_OK) {
      (void)nalloc_descriptor_span_try_quarantine(layout, anchor,
                                                  size_record->slab_pages);
      return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_FAILED, committed};
    }
  }
  if (!nalloc_descriptor_span_try_publish(
          layout, anchor, size_record->slab_pages, descriptor)) {
    (void)nalloc_descriptor_span_try_quarantine(layout, anchor,
                                                size_record->slab_pages);
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                      NALLOC_VM_OK};
  }
  return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_OK, NALLOC_VM_OK};
}

static nalloc_small_slab_result
nalloc_small_slab_abort_reserved(nalloc_page_arena *arena,
                                 const nalloc_geometry_layout *layout,
                                 nalloc_page_id anchor, uint16_t page_count,
                                 nalloc_small_slab_result failure) {
  return nalloc_page_arena_try_release_range(arena, layout, anchor, page_count)
             ? failure
             : (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                          failure.operation_status};
}

nalloc_small_slab_result nalloc_small_slab_create(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, nalloc_class_id size_class,
    uint8_t start_entry, nalloc_page_id *anchor) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  if (arena == NULL || !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_vm_backend_is_complete(backend) || anchor == NULL ||
      size_record == NULL ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      (arena->chunk_count != 0U && start_entry >= arena->chunk_count)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID,
                                      NALLOC_VM_INVALID_ARGUMENT};
  }
  if (arena->chunk_count == 0U) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_NO_CAPACITY,
                                      NALLOC_VM_OK};
  }

  const uint16_t page_count = size_record->slab_pages;
  nalloc_page_id reserved = nalloc_page_id_invalid();
  if (!nalloc_page_arena_allocate_range(arena, layout, start_entry, page_count,
                                        &reserved)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_NO_CAPACITY,
                                      NALLOC_VM_OK};
  }
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (!nalloc_page_descriptor_make_slab(
          (nalloc_small_slab_descriptor_fields){
              .owner = arena->owner,
              .anchor = nalloc_geometry_page_in_chunk(reserved),
              .size_class = size_class,
              .shape_id = nalloc_size_class_shape_id(size_class),
              .flags = NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED,
          },
          &descriptor)) {
    return nalloc_small_slab_abort_reserved(
        arena, layout, reserved, page_count,
        (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID,
                                   NALLOC_VM_INVALID_ARGUMENT});
  }

  nalloc_bitmap_plane_records records;
  const nalloc_metadata_transaction_result metadata =
      nalloc_bitmap_plane_prepare(layout, reserved, arena->owner, backend,
                                  &records);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return nalloc_small_slab_abort_reserved(
        arena, layout, reserved, page_count,
        nalloc_small_slab_metadata_result(metadata));
  }
  if (!nalloc_local_bitmap_initialize(
          records.local, nalloc_size_class_slot_count(size_record), true)) {
    return nalloc_small_slab_abort_reserved(
        arena, layout, reserved, page_count,
        (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                   NALLOC_VM_OK});
  }
  nalloc_remote_bitmap_initialize(records.remote);

  nalloc_descriptor_span_free_state payload_state =
      NALLOC_DESCRIPTOR_SPAN_FRESH;
  const nalloc_page_arena_result payload_result =
      nalloc_page_arena_prepare_reserved_range(arena, layout, backend, reserved,
                                               page_count, &payload_state);
  if (payload_result.outcome != NALLOC_PAGE_ARENA_OK) {
    const nalloc_small_slab_result failure =
        nalloc_small_slab_arena_result(payload_result);
    if (payload_result.outcome == NALLOC_PAGE_ARENA_SKIPPED ||
        payload_result.outcome == NALLOC_PAGE_ARENA_RETRYABLE) {
      return nalloc_small_slab_abort_reserved(arena, layout, reserved,
                                              page_count, failure);
    }
    return failure;
  }

  const uintptr_t payload =
      nalloc_geometry_page_address(&layout->geometry, reserved);
  if (payload_state != NALLOC_DESCRIPTOR_SPAN_RETAINED) {
    const nalloc_vm_status committed = nalloc_vm_commit(
        backend, payload, (size_t)page_count * layout->page_size);
    if (committed != NALLOC_VM_OK) {
      return nalloc_page_arena_quarantine_reserved_range(arena, layout,
                                                         reserved, page_count)
                 ? (nalloc_small_slab_result){NALLOC_SMALL_SLAB_FAILED,
                                              committed}
                 : (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                              committed};
    }
  }

  const nalloc_page_arena_result published =
      nalloc_page_arena_publish_slot_range(arena, layout, reserved, page_count,
                                           descriptor);
  const nalloc_small_slab_result result =
      nalloc_small_slab_arena_result(published);
  if (result.outcome == NALLOC_SMALL_SLAB_OK) {
    (void)nalloc_page_arena_advise_huge_if_full(arena, layout, backend,
                                                reserved);
    *anchor = reserved;
  } else {
    (void)nalloc_page_arena_quarantine_reserved_range(arena, layout, reserved,
                                                      page_count);
  }
  return result;
}

static bool nalloc_small_slab_descriptor_matches(
    nalloc_page_descriptor descriptor, nalloc_owner_token owner,
    nalloc_class_id size_class, nalloc_page_id anchor) {
  return nalloc_page_descriptor_kind(descriptor) == NALLOC_PAGE_KIND_SLAB &&
         nalloc_owner_token_equal(nalloc_page_descriptor_slab_owner(descriptor),
                                  owner) &&
         nalloc_page_descriptor_slab_class(descriptor).value ==
             size_class.value &&
         nalloc_page_descriptor_slab_anchor(descriptor).value ==
             nalloc_geometry_page_in_chunk(anchor).value &&
         nalloc_page_descriptor_slab_shape(descriptor) ==
             nalloc_size_class_shape_id(size_class) &&
         nalloc_page_descriptor_slab_flags(descriptor) ==
             NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED;
}

static bool
nalloc_small_slab_descriptor_read(const nalloc_geometry_layout *layout,
                                  nalloc_page_id page,
                                  nalloc_page_descriptor *descriptor) {
  uintptr_t address = 0U;
  if (layout == NULL || descriptor == NULL ||
      !nalloc_geometry_try_descriptor(&layout->geometry, page, &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     address)) {
    return false;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *descriptor = *(const nalloc_page_descriptor *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}

bool nalloc_small_slab_try_allocate_local(const nalloc_geometry_layout *layout,
                                          nalloc_owner_token owner,
                                          nalloc_class_id size_class,
                                          nalloc_page_id anchor,
                                          uintptr_t *address) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  nalloc_page_descriptor descriptor;
  nalloc_bitmap_plane_records records;
  if (address == NULL || size_record == NULL ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_small_slab_descriptor_read(layout, anchor, &descriptor) ||
      !nalloc_small_slab_descriptor_matches(descriptor, owner, size_class,
                                            anchor) ||
      !nalloc_bitmap_plane_resolve(layout, anchor, &records) ||
      !nalloc_local_bitmap_is_canonical(records.local) ||
      records.local->slot_count != nalloc_size_class_slot_count(size_record)) {
    return false;
  }
  uintptr_t candidate = 0U;
  if (!nalloc_small_slab_allocate_local(layout, size_class, anchor,
                                        &candidate)) {
    return false;
  }
  *address = candidate;
  return true;
}

static nalloc_small_slab_probe_outcome nalloc_small_slab_probe_invalid(void) {
  return NALLOC_SMALL_SLAB_PROBE_INVALID;
}

static nalloc_small_slab_probe_outcome
nalloc_small_slab_snapshot_impl(const nalloc_geometry_layout *layout,
                                nalloc_owner_token owner, nalloc_page_id page,
                                nalloc_small_slab_snapshot *snapshot,
                                uint16_t *page_advance) {
  nalloc_page_descriptor descriptor;
  if (snapshot == NULL ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_small_slab_descriptor_read(layout, page, &descriptor)) {
    return nalloc_small_slab_probe_invalid();
  }
  const nalloc_page_kind kind = nalloc_page_descriptor_kind(descriptor);
  if (nalloc_page_descriptor_is_free(descriptor)) {
    if (page_advance != NULL) {
      *page_advance = 1U;
    }
    return NALLOC_SMALL_SLAB_PROBE_NOT_TARGET;
  }
  if (kind != NALLOC_PAGE_KIND_SLAB) {
    if (page_advance != NULL) {
      *page_advance = 1U;
    }
    return NALLOC_SMALL_SLAB_PROBE_OTHER_ALLOCATION;
  }
  if (!nalloc_owner_token_equal(nalloc_page_descriptor_slab_owner(descriptor),
                                owner)) {
    return nalloc_small_slab_probe_invalid();
  }
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  nalloc_page_id anchor = nalloc_page_id_invalid();
  if (size_record == NULL ||
      !nalloc_geometry_try_page_id_in_same_chunk(
          &layout->geometry, page,
          nalloc_page_descriptor_slab_anchor(descriptor), &anchor) ||
      !nalloc_small_slab_descriptor_matches(descriptor, owner, size_class,
                                            anchor) ||
      anchor.value > page.value ||
      size_record->slab_pages >
          NALLOC_CHUNK_PAGES - nalloc_geometry_page_in_chunk(anchor).value ||
      page.value - anchor.value >= size_record->slab_pages) {
    return nalloc_small_slab_probe_invalid();
  }
  if (!nalloc_page_id_equal(page, anchor)) {
    if (page_advance != NULL) {
      *page_advance =
          (uint16_t)(size_record->slab_pages - (page.value - anchor.value));
    }
    return NALLOC_SMALL_SLAB_PROBE_NOT_TARGET;
  }
  nalloc_bitmap_plane_records records;
  if (!nalloc_bitmap_plane_resolve(layout, anchor, &records) ||
      !nalloc_local_bitmap_is_canonical(records.local) ||
      records.local->slot_count != nalloc_size_class_slot_count(size_record)) {
    return nalloc_small_slab_probe_invalid();
  }
  nalloc_bitmap_snapshot bitmap;
  if (!nalloc_bitmap_try_snapshot(records.local, records.remote, &bitmap)) {
    return nalloc_small_slab_probe_invalid();
  }
  const nalloc_small_slab_snapshot candidate = {
      .anchor = anchor,
      .size_class = size_class,
      .reserved = 0U,
      .available = bitmap.available,
      .remote_pending = bitmap.remote_pending,
      .live = bitmap.live,
  };
  *snapshot = candidate;
  if (page_advance != NULL) {
    *page_advance = size_record->slab_pages;
  }
  return NALLOC_SMALL_SLAB_PROBE_READY;
}

nalloc_small_slab_probe_outcome
nalloc_small_slab_try_snapshot(const nalloc_geometry_layout *layout,
                               nalloc_owner_token owner, nalloc_page_id page,
                               nalloc_small_slab_snapshot *snapshot) {
  return nalloc_small_slab_snapshot_impl(layout, owner, page, snapshot, NULL);
}

nalloc_small_slab_probe_outcome
nalloc_small_slab_poll_snapshot(const nalloc_geometry_layout *layout,
                                nalloc_owner_token owner, nalloc_page_id page,
                                nalloc_small_slab_snapshot *snapshot,
                                uint16_t *page_advance) {
  if (page_advance == NULL) {
    return nalloc_small_slab_probe_invalid();
  }
  return nalloc_small_slab_snapshot_impl(layout, owner, page, snapshot,
                                         page_advance);
}

nalloc_small_slab_probe_outcome nalloc_small_slab_try_local_probe(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    nalloc_class_id size_class, nalloc_page_id page, uint16_t *available) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  nalloc_page_descriptor descriptor;
  if (available == NULL || size_record == NULL ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_small_slab_descriptor_read(layout, page, &descriptor)) {
    return nalloc_small_slab_probe_invalid();
  }
  if (nalloc_page_descriptor_kind(descriptor) != NALLOC_PAGE_KIND_SLAB ||
      !nalloc_owner_token_equal(nalloc_page_descriptor_slab_owner(descriptor),
                                owner) ||
      nalloc_page_descriptor_slab_class(descriptor).value != size_class.value) {
    return NALLOC_SMALL_SLAB_PROBE_NOT_TARGET;
  }
  nalloc_page_id anchor = nalloc_page_id_invalid();
  if (!nalloc_geometry_try_page_id_in_same_chunk(
          &layout->geometry, page,
          nalloc_page_descriptor_slab_anchor(descriptor), &anchor)) {
    return nalloc_small_slab_probe_invalid();
  }
  if (!nalloc_page_id_equal(page, anchor)) {
    return NALLOC_SMALL_SLAB_PROBE_NOT_TARGET;
  }
  nalloc_bitmap_plane_records records;
  if (!nalloc_small_slab_descriptor_matches(descriptor, owner, size_class,
                                            anchor) ||
      !nalloc_bitmap_plane_resolve(layout, anchor, &records) ||
      !nalloc_local_bitmap_is_canonical(records.local) ||
      records.local->slot_count != nalloc_size_class_slot_count(size_record)) {
    return nalloc_small_slab_probe_invalid();
  }
  *available = nalloc_local_bitmap_available_if_valid(records.local);
  return NALLOC_SMALL_SLAB_PROBE_READY;
}

bool nalloc_small_slab_try_local_available(const nalloc_geometry_layout *layout,
                                           nalloc_owner_token owner,
                                           nalloc_class_id size_class,
                                           nalloc_page_id anchor,
                                           uint16_t *available) {
  return nalloc_small_slab_try_local_probe(layout, owner, size_class, anchor,
                                           available) ==
         NALLOC_SMALL_SLAB_PROBE_READY;
}

bool nalloc_small_slab_try_return_local_routed(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    uintptr_t address, nalloc_small_slab_local_return *returned) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor;
  if (returned == NULL ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_geometry_try_page_id(&layout->geometry, address, &page) ||
      !nalloc_small_slab_descriptor_read(layout, page, &descriptor) ||
      nalloc_page_descriptor_kind(descriptor) != NALLOC_PAGE_KIND_SLAB ||
      !nalloc_owner_token_equal(nalloc_page_descriptor_slab_owner(descriptor),
                                owner)) {
    return false;
  }
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_chunk_page_id local_anchor =
      nalloc_page_descriptor_slab_anchor(descriptor);
  nalloc_page_id anchor = nalloc_page_id_invalid();
  nalloc_slot_id slot = nalloc_slot_id_invalid();
  nalloc_bitmap_plane_records records;
  if (nalloc_size_class_try_record(size_class) == NULL ||
      nalloc_page_descriptor_slab_shape(descriptor) !=
          nalloc_size_class_shape_id(size_class) ||
      nalloc_page_descriptor_slab_flags(descriptor) !=
          NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED ||
      !nalloc_geometry_try_page_id_in_same_chunk(&layout->geometry, page,
                                                 local_anchor, &anchor) ||
      !nalloc_size_class_try_slot(
          size_class, nalloc_geometry_page_address(&layout->geometry, anchor),
          address, &slot) ||
      !nalloc_bitmap_plane_resolve(layout, anchor, &records) ||
      !nalloc_local_bitmap_is_canonical(records.local)) {
    return false;
  }
  const bool was_full = !nalloc_local_bitmap_has_available(records.local);
  if (!nalloc_local_bitmap_try_return(records.local, slot)) {
    return false;
  }
  *returned = (nalloc_small_slab_local_return){
      .anchor = anchor,
      .size_class = size_class,
      .was_full = was_full,
      .reserved = {0U, 0U},
  };
  return true;
}

bool nalloc_small_slab_try_return_local(const nalloc_geometry_layout *layout,
                                        nalloc_owner_token owner,
                                        uintptr_t address) {
  nalloc_small_slab_local_return returned;
  return nalloc_small_slab_try_return_local_routed(layout, owner, address,
                                                   &returned);
}

bool nalloc_small_slab_try_usable_size(const nalloc_geometry_layout *layout,
                                       uintptr_t address, size_t *usable_size) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_id anchor = nalloc_page_id_invalid();
  nalloc_slot_id slot = nalloc_slot_id_invalid();
  nalloc_page_descriptor descriptor;
  if (usable_size == NULL ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_geometry_try_page_id(&layout->geometry, address, &page) ||
      !nalloc_small_slab_descriptor_read(layout, page, &descriptor) ||
      nalloc_page_descriptor_kind(descriptor) != NALLOC_PAGE_KIND_SLAB) {
    return false;
  }
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_size_class_record *const record =
      nalloc_size_class_try_record(size_class);
  if (record == NULL ||
      nalloc_page_descriptor_slab_shape(descriptor) !=
          nalloc_size_class_shape_id(size_class) ||
      nalloc_page_descriptor_slab_flags(descriptor) !=
          NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED ||
      !nalloc_geometry_try_page_id_in_same_chunk(
          &layout->geometry, page,
          nalloc_page_descriptor_slab_anchor(descriptor), &anchor) ||
      !nalloc_size_class_try_slot(
          size_class, nalloc_geometry_page_address(&layout->geometry, anchor),
          address, &slot)) {
    return false;
  }
  *usable_size = nalloc_size_class_size(record);
  return true;
}

bool nalloc_small_slab_try_return_remote(const nalloc_geometry_layout *layout,
                                         nalloc_owner_token current_owner,
                                         uintptr_t address) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor;
  if (!nalloc_owner_token_is_valid(current_owner) ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_geometry_try_page_id(&layout->geometry, address, &page) ||
      !nalloc_small_slab_descriptor_read(layout, page, &descriptor) ||
      nalloc_page_descriptor_kind(descriptor) != NALLOC_PAGE_KIND_SLAB) {
    return false;
  }
  const nalloc_owner_token target_owner =
      nalloc_page_descriptor_slab_owner(descriptor);
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  nalloc_page_id anchor = nalloc_page_id_invalid();
  nalloc_slot_id slot = nalloc_slot_id_invalid();
  nalloc_bitmap_plane_records records;
  if (!nalloc_owner_token_is_valid(target_owner) ||
      nalloc_owner_token_equal(target_owner, current_owner) ||
      nalloc_size_class_try_record(size_class) == NULL ||
      nalloc_page_descriptor_slab_shape(descriptor) !=
          nalloc_size_class_shape_id(size_class) ||
      nalloc_page_descriptor_slab_flags(descriptor) !=
          NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED ||
      !nalloc_geometry_try_page_id_in_same_chunk(
          &layout->geometry, page,
          nalloc_page_descriptor_slab_anchor(descriptor), &anchor) ||
      !nalloc_size_class_try_slot(
          size_class, nalloc_geometry_page_address(&layout->geometry, anchor),
          address, &slot) ||
      !nalloc_bitmap_plane_resolve(layout, anchor, &records) ||
      !nalloc_remote_bitmap_atomics_are_lock_free(records.remote)) {
    return false;
  }
  return nalloc_remote_bitmap_try_return(
      records.remote,
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class)),
      slot);
}

bool nalloc_small_slab_try_drain_remote(const nalloc_geometry_layout *layout,
                                        nalloc_owner_token owner,
                                        nalloc_class_id size_class,
                                        nalloc_page_id anchor,
                                        nalloc_bitmap_drain_result *result) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  nalloc_page_descriptor descriptor;
  nalloc_bitmap_plane_records records;
  if (result == NULL || size_record == NULL ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_small_slab_descriptor_read(layout, anchor, &descriptor) ||
      !nalloc_small_slab_descriptor_matches(descriptor, owner, size_class,
                                            anchor) ||
      !nalloc_bitmap_plane_resolve(layout, anchor, &records) ||
      !nalloc_local_bitmap_is_canonical(records.local) ||
      records.local->slot_count != nalloc_size_class_slot_count(size_record) ||
      !nalloc_remote_bitmap_atomics_are_lock_free(records.remote)) {
    return false;
  }
  return nalloc_remote_bitmap_try_drain(records.local, records.remote, result);
}

bool nalloc_small_slab_try_empty_after_drain(
    const nalloc_geometry_layout *layout, nalloc_owner_token owner,
    nalloc_class_id size_class, nalloc_page_id anchor, bool *empty) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  nalloc_page_descriptor descriptor;
  nalloc_bitmap_plane_records records;
  nalloc_bitmap_drain_result drained;
  if (empty == NULL || size_record == NULL ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_small_slab_descriptor_read(layout, anchor, &descriptor) ||
      !nalloc_small_slab_descriptor_matches(descriptor, owner, size_class,
                                            anchor) ||
      !nalloc_bitmap_plane_resolve(layout, anchor, &records) ||
      !nalloc_local_bitmap_is_canonical(records.local) ||
      records.local->slot_count != nalloc_size_class_slot_count(size_record) ||
      !nalloc_remote_bitmap_atomics_are_lock_free(records.remote)) {
    return false;
  }
  nalloc_remote_bitmap_drain_report(records.local, records.remote, &drained);
  if (drained.overlap_with_local) {
    return false;
  }
  *empty = nalloc_local_bitmap_available(records.local) ==
           nalloc_size_class_slot_count(size_record);
  return true;
}

bool nalloc_small_slab_retire_empty(nalloc_page_arena *arena,
                                    const nalloc_geometry_layout *layout,
                                    nalloc_class_id size_class,
                                    nalloc_page_id anchor) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  nalloc_page_descriptor descriptor;
  nalloc_bitmap_plane_records records;
  if (arena == NULL || size_record == NULL ||
      !nalloc_small_slab_page_geometry_is_supported(layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_small_slab_descriptor_read(layout, anchor, &descriptor) ||
      !nalloc_small_slab_descriptor_matches(descriptor, arena->owner,
                                            size_class, anchor) ||
      !nalloc_bitmap_plane_resolve(layout, anchor, &records) ||
      !nalloc_local_bitmap_is_canonical(records.local) ||
      records.local->slot_count != nalloc_size_class_slot_count(size_record) ||
      nalloc_local_bitmap_available_if_valid(records.local) !=
          records.local->slot_count ||
      nalloc_remote_bitmap_pending(records.remote, records.local->word_count) !=
          0U) {
    return false;
  }
  nalloc_page_id container = nalloc_page_id_invalid();
  if (nalloc_small_slab_page_container(layout, anchor, &container)) {
    if (!nalloc_descriptor_span_try_retire(
            layout, anchor, size_record->slab_pages, descriptor)) {
      return false;
    }
    if (nalloc_page_container_return(
            layout, container, NALLOC_PAGE_CONTAINER_PAGES,
            (nalloc_page_range){anchor, size_record->slab_pages})) {
      return true;
    }
    (void)nalloc_descriptor_span_try_publish(
        layout, anchor, size_record->slab_pages, descriptor);
    return false;
  }
  return nalloc_page_arena_try_release_described_range(arena, layout, anchor,
                                                       size_record->slab_pages);
}

bool nalloc_small_slab_page_container(const nalloc_geometry_layout *layout,
                                      nalloc_page_id anchor,
                                      nalloc_page_id *container) {
  nalloc_extent_partition_route route;
  if (layout == NULL || container == NULL || !nalloc_page_id_is_valid(anchor) ||
      anchor.value >= layout->geometry.page_count ||
      nalloc_extent_partition_try_classify(
          layout->geometry.profile, nalloc_geometry_chunk_id(anchor), &route) !=
          NALLOC_EXTENT_PARTITION_CHUNK_EXTENT ||
      nalloc_extent_class_record_for(route.extent_class)->usable_pages !=
          NALLOC_PAGE_CONTAINER_PAGES) {
    return false;
  }
  *container = nalloc_page_id_make(
      (nalloc_geometry_chunk_id(anchor).value - route.chunk_offset)
      << NALLOC_CHUNK_PAGE_SHIFT);
  return true;
}
