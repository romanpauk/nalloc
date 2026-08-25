#include "nalloc/internal/run_plane.h"

#include "nalloc/internal/metadata_plane.h"

static nalloc_metadata_transaction_result
nalloc_run_plane_invalid_result(void) {
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

static bool
nalloc_run_plane_page_is_ordinary(const nalloc_geometry_layout *layout,
                                  nalloc_page_id page) {
  return layout != NULL && nalloc_page_id_is_valid(page) &&
         page.value < layout->geometry.page_count &&
         layout->ordinary_chunk_count != 0U &&
         layout->ordinary_chunk_count <= layout->geometry.chunk_count &&
         nalloc_geometry_chunk_id_unchecked(page).value <
             layout->ordinary_chunk_count;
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
  if (record == NULL || !nalloc_run_plane_page_is_ordinary(layout, page) ||
      !nalloc_geometry_layout_run_commit_location_checked(layout, page,
                                                          &location)) {
    return nalloc_run_plane_invalid_result();
  }

  const nalloc_metadata_transaction_result result =
      nalloc_metadata_deep_page_ensure(layout, &location, owner, backend,
                                       nalloc_run_plane_page_initialize, NULL);
  if (result.outcome == NALLOC_METADATA_TRANSACTION_READY) {
    // Target READY acquire-publishes every run record in this native page.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    *record = (nalloc_run_head_record *)location.record;
    // NOLINTEND(performance-no-int-to-ptr)
  }
  return result;
}

bool nalloc_run_plane_resolve(void *context, nalloc_page_id page,
                              nalloc_run_head_record **record) {
  const nalloc_geometry_layout *const layout =
      (const nalloc_geometry_layout *)context;
  nalloc_geometry_run_commit_location location;
  if (record == NULL || !nalloc_run_plane_page_is_ordinary(layout, page) ||
      !nalloc_geometry_layout_run_commit_location_checked(layout, page,
                                                          &location) ||
      !nalloc_metadata_deep_page_is_ready(&location)) {
    return false;
  }
  // The three acquire observations prove this exact target record accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *record = (nalloc_run_head_record *)location.record;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}
