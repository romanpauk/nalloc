#include "nalloc/internal/metadata_plane.h"

// The callback ABI deliberately keeps address and length in their VM types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status nalloc_metadata_commit_page_initialize(void *context,
                                                        uintptr_t address,
                                                        size_t bytes) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  (void)context;
  if (bytes % NALLOC_METADATA_COMMIT_RECORD_BYTES != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_metadata_commit_record *const records =
      (nalloc_metadata_commit_record *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_metadata_commit_array_initialize(
             records, bytes / NALLOC_METADATA_COMMIT_RECORD_BYTES)
             ? NALLOC_VM_OK
             : NALLOC_VM_UNSUPPORTED;
}

nalloc_metadata_transaction_result nalloc_metadata_page_ensure(
    const nalloc_geometry_layout *layout,
    nalloc_geometry_region_kind target_region, uintptr_t target_address,
    nalloc_owner_token owner, const nalloc_vm_backend *backend,
    nalloc_metadata_initializer_fn initializer, void *initializer_context) {
  nalloc_geometry_commit_location location;
  if (initializer == NULL ||
      !nalloc_geometry_layout_try_commit_location(layout, target_region,
                                                  target_address, &location)) {
    return (nalloc_metadata_transaction_result){
        .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
        .operation_status = NALLOC_VM_INVALID_ARGUMENT,
    };
  }

  // The guarded bootstrap commits and initializes this root record before it
  // publishes the layout.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_metadata_commit_record *const root_record =
      (nalloc_metadata_commit_record *)location.root_record;
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_metadata_transaction_result state =
      nalloc_metadata_transaction_execute(
          root_record, owner, backend, location.state_page, layout->page_size,
          nalloc_metadata_commit_page_initialize, NULL);
  if (state.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return state;
  }

  // State-page READY is an acquire observation of its initialization.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_metadata_commit_record *const state_record =
      (nalloc_metadata_commit_record *)location.state_record;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_metadata_transaction_execute(
      state_record, owner, backend, location.target_page, layout->page_size,
      initializer, initializer_context);
}

bool nalloc_metadata_page_is_ready(const nalloc_geometry_layout *layout,
                                   nalloc_geometry_region_kind target_region,
                                   uintptr_t target_address) {
  nalloc_geometry_commit_location location;
  if (!nalloc_geometry_layout_try_commit_location(layout, target_region,
                                                  target_address, &location)) {
    return false;
  }
  // Bootstrap keeps root records accessible until heap teardown.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_metadata_commit_record *const root_record =
      (const nalloc_metadata_commit_record *)location.root_record;
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_metadata_commit_snapshot root;
  if (!nalloc_metadata_commit_snapshot_read(root_record, &root) ||
      root.state != NALLOC_METADATA_COMMITTED) {
    return false;
  }
  // Root COMMITTED acquire-publishes the state page.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_metadata_commit_record *const state_record =
      (const nalloc_metadata_commit_record *)location.state_record;
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_metadata_commit_snapshot state;
  return nalloc_metadata_commit_snapshot_read(state_record, &state) &&
         state.state == NALLOC_METADATA_COMMITTED;
}

nalloc_metadata_transaction_result nalloc_metadata_deep_page_ensure(
    const nalloc_geometry_layout *layout,
    const nalloc_geometry_deep_commit_location *location,
    nalloc_owner_token owner, const nalloc_vm_backend *backend,
    nalloc_metadata_initializer_fn initializer, void *initializer_context) {
  if (layout == NULL || location == NULL || initializer == NULL) {
    return (nalloc_metadata_transaction_result){
        .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
        .operation_status = NALLOC_VM_INVALID_ARGUMENT,
    };
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_metadata_commit_record *const top_record =
      (nalloc_metadata_commit_record *)location->top_record;
  nalloc_metadata_commit_record *const root_record =
      (nalloc_metadata_commit_record *)location->root_record;
  nalloc_metadata_commit_record *const state_record =
      (nalloc_metadata_commit_record *)location->state_record;
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_metadata_transaction_result result =
      nalloc_metadata_transaction_execute(
          top_record, owner, backend, location->root_page, layout->page_size,
          nalloc_metadata_commit_page_initialize, NULL);
  if (result.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return result;
  }
  result = nalloc_metadata_transaction_execute(
      root_record, owner, backend, location->state_page, layout->page_size,
      nalloc_metadata_commit_page_initialize, NULL);
  if (result.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return result;
  }
  return nalloc_metadata_transaction_execute(
      state_record, owner, backend, location->target_page, layout->page_size,
      initializer, initializer_context);
}

static bool nalloc_metadata_deep_record_is_ready(uintptr_t address) {
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_metadata_commit_record *const record =
      (const nalloc_metadata_commit_record *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_metadata_commit_snapshot snapshot;
  return nalloc_metadata_commit_snapshot_read(record, &snapshot) &&
         snapshot.state == NALLOC_METADATA_COMMITTED;
}

bool nalloc_metadata_deep_page_is_ready(
    const nalloc_geometry_deep_commit_location *location) {
  return location != NULL &&
         nalloc_metadata_deep_record_is_ready(location->top_record) &&
         nalloc_metadata_deep_record_is_ready(location->root_record) &&
         nalloc_metadata_deep_record_is_ready(location->state_record);
}
