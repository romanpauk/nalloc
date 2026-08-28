#include "nalloc/internal/unit_slab_plane.h"

#include <string.h>

#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/slab_plane.h"

static nalloc_metadata_transaction_result
nalloc_unit_slab_plane_invalid_result(void) {
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

// Callback parameters retain the VM initializer ABI.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status nalloc_unit_slab_head_page_initialize(void *context,
                                                              uintptr_t address,
                                                              size_t bytes) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  (void)context;
  if (bytes == 0U || bytes % sizeof(nalloc_unit_slab_head) != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  (void)memset((void *)address, 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_metadata_transaction_result
nalloc_unit_slab_plane_prepare(const nalloc_geometry_layout *layout,
                               const nalloc_vm_backend *backend,
                               nalloc_page_id anchor, nalloc_owner_token owner,
                               nalloc_unit_slab_plane_records *records) {
  if (layout == NULL || records == NULL || !nalloc_page_id_is_valid(anchor) ||
      anchor.value >= layout->geometry.page_count ||
      !nalloc_owner_token_is_valid(owner) ||
      !nalloc_vm_backend_is_complete(backend)) {
    return nalloc_unit_slab_plane_invalid_result();
  }
  nalloc_geometry_run_commit_location head_location;
  if (!nalloc_geometry_layout_run_commit_location_checked(layout, anchor,
                                                          &head_location)) {
    return nalloc_unit_slab_plane_invalid_result();
  }
  nalloc_metadata_transaction_result result = nalloc_metadata_deep_page_ensure(
      layout, &head_location, owner, backend,
      nalloc_unit_slab_head_page_initialize, NULL);
  if (result.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return result;
  }
  nalloc_slab_plane_records bitmap_records;
  result = nalloc_slab_plane_prepare(layout, anchor, owner, backend,
                                     &bitmap_records);
  if (result.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return result;
  }
  *records = (nalloc_unit_slab_plane_records){
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      .head = (nalloc_unit_slab_head *)head_location.record,
      .local = (nalloc_unit_slab_local_returns *)bitmap_records.local,
      .remote = (nalloc_unit_slab_remote_returns *)bitmap_records.remote,
  };
  return result;
}

bool nalloc_unit_slab_plane_publish(const nalloc_geometry *geometry,
                                    nalloc_page_id anchor,
                                    nalloc_owner_token owner,
                                    uint32_t generation, uint16_t cell_count,
                                    uint8_t flags,
                                    nalloc_unit_slab_plane_records records) {
  return records.head != NULL && records.local != NULL &&
         records.remote != NULL &&
         nalloc_unit_slab_initialize_private(anchor, owner, generation,
                                             cell_count, flags, records.head,
                                             records.local, records.remote) &&
         nalloc_unit_slab_head_is_canonical(geometry, records.head);
}

bool nalloc_unit_slab_plane_resolve(const nalloc_geometry_layout *layout,
                                    nalloc_page_id anchor,
                                    nalloc_unit_slab_plane_records *records) {
  nalloc_geometry_run_commit_location head_location;
  nalloc_slab_plane_records bitmap_records;
  if (layout == NULL || records == NULL ||
      !nalloc_geometry_layout_run_commit_location_checked(layout, anchor,
                                                          &head_location) ||
      !nalloc_metadata_deep_page_is_ready(&head_location) ||
      !nalloc_slab_plane_resolve(layout, anchor, &bitmap_records) ||
      !nalloc_unit_slab_head_is_canonical(
          &layout->geometry,
          // NOLINTNEXTLINE(performance-no-int-to-ptr)
          (const nalloc_unit_slab_head *)head_location.record)) {
    return false;
  }
  *records = (nalloc_unit_slab_plane_records){
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      .head = (nalloc_unit_slab_head *)head_location.record,
      .local = (nalloc_unit_slab_local_returns *)bitmap_records.local,
      .remote = (nalloc_unit_slab_remote_returns *)bitmap_records.remote,
  };
  return true;
}

bool nalloc_unit_slab_plane_restore(nalloc_unit_slab_plane_records records) {
  if (records.head == NULL || records.local == NULL || records.remote == NULL) {
    return false;
  }
  uint64_t returned_words[NALLOC_UNIT_SLAB_WORDS];
  nalloc_unit_slab_drain_summary snapshot;
  if (!nalloc_unit_slab_returns_snapshot_checked(records.local, records.remote,
                                                 records.head->cell_count,
                                                 returned_words, &snapshot) ||
      snapshot.overlap || snapshot.out_of_shape ||
      !nalloc_unit_slab_returned_words_are_empty(returned_words)) {
    return false;
  }
  *records.head = (nalloc_unit_slab_head){0};
  return true;
}
