#include "nalloc/internal/run_plane.h"

#include "nalloc/internal/metadata_plane.h"

static nalloc_metadata_transaction_result
nalloc_run_plane_invalid_result(void) {
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

// Callback parameters retain the VM initializer ABI.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status nalloc_run_plane_page_initialize(void *context,
                                                         uintptr_t address,
                                                         size_t bytes) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  (void)context;
  if (bytes % sizeof(nalloc_run_head_record) != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_run_head_record *const records = (nalloc_run_head_record *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_run_head_array_initialize(
             records, bytes / sizeof(nalloc_run_head_record))
             ? NALLOC_VM_OK
             : NALLOC_VM_UNSUPPORTED;
}

nalloc_metadata_transaction_result
nalloc_run_plane_prepare(const nalloc_geometry_layout *layout,
                         nalloc_page_id page, nalloc_owner_token owner,
                         const nalloc_vm_backend *backend,
                         nalloc_run_head_record **record) {
  nalloc_geometry_run_commit_location location;
  if (record == NULL || !nalloc_geometry_layout_run_commit_location_checked(
                            layout, page, &location)) {
    return nalloc_run_plane_invalid_result();
  }

  // The guarded bootstrap eagerly commits and initializes the top record.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_metadata_commit_record *const top_record =
      (nalloc_metadata_commit_record *)location.top_record;
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_metadata_transaction_result result =
      nalloc_metadata_transaction_execute(
          top_record, owner, backend, location.root_page, layout->page_size,
          nalloc_metadata_commit_page_initialize, NULL);
  if (result.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return result;
  }

  // Top READY acquire-publishes the root-record page.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_metadata_commit_record *const root_record =
      (nalloc_metadata_commit_record *)location.root_record;
  // NOLINTEND(performance-no-int-to-ptr)
  result = nalloc_metadata_transaction_execute(
      root_record, owner, backend, location.state_page, layout->page_size,
      nalloc_metadata_commit_page_initialize, NULL);
  if (result.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return result;
  }

  // Root READY acquire-publishes the run-state page.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_metadata_commit_record *const state_record =
      (nalloc_metadata_commit_record *)location.state_record;
  // NOLINTEND(performance-no-int-to-ptr)
  result = nalloc_metadata_transaction_execute(
      state_record, owner, backend, location.target_page, layout->page_size,
      nalloc_run_plane_page_initialize, NULL);
  if (result.outcome == NALLOC_METADATA_TRANSACTION_READY) {
    // Target READY acquire-publishes every run record in this native page.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    *record = (nalloc_run_head_record *)location.record;
    // NOLINTEND(performance-no-int-to-ptr)
  }
  return result;
}

static bool nalloc_run_plane_record_is_committed(uintptr_t address) {
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_metadata_commit_record *const record =
      (const nalloc_metadata_commit_record *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_metadata_commit_snapshot snapshot;
  return nalloc_metadata_commit_snapshot_read(record, &snapshot) &&
         snapshot.state == NALLOC_METADATA_COMMITTED;
}

bool nalloc_run_plane_resolve(void *context, nalloc_page_id page,
                              nalloc_run_head_record **record) {
  const nalloc_geometry_layout *const layout =
      (const nalloc_geometry_layout *)context;
  nalloc_geometry_run_commit_location location;
  if (record == NULL ||
      !nalloc_geometry_layout_run_commit_location_checked(layout, page,
                                                          &location) ||
      !nalloc_run_plane_record_is_committed(location.top_record) ||
      !nalloc_run_plane_record_is_committed(location.root_record) ||
      !nalloc_run_plane_record_is_committed(location.state_record)) {
    return false;
  }
  // The three acquire observations prove this exact target record accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *record = (nalloc_run_head_record *)location.record;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}
