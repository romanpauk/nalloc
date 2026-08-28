#include "nalloc/internal/bitmap_plane.h"

#include <string.h>

#include "nalloc/internal/metadata_plane.h"

static nalloc_metadata_transaction_result
nalloc_bitmap_plane_invalid_result(void) {
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

// Callback parameters retain the VM initializer ABI.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status
nalloc_bitmap_plane_local_page_initialize(void *context, uintptr_t address,
                                          size_t bytes) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  (void)context;
  if (bytes % NALLOC_GEOMETRY_LOCAL_RECORD_BYTES != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  (void)memset((void *)address, 0, bytes);
  // NOLINTEND(performance-no-int-to-ptr)
  return NALLOC_VM_OK;
}

// Callback parameters retain the VM initializer ABI.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status
nalloc_bitmap_plane_remote_page_initialize(void *context, uintptr_t address,
                                           size_t bytes) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  (void)context;
  if (bytes % NALLOC_GEOMETRY_REMOTE_RECORD_BYTES != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_remote_bitmap *const records = (nalloc_remote_bitmap *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  const size_t count = bytes / NALLOC_GEOMETRY_REMOTE_RECORD_BYTES;
  for (size_t index = 0U; index < count; ++index) {
    nalloc_remote_bitmap_initialize(&records[index]);
  }
  return NALLOC_VM_OK;
}

nalloc_metadata_transaction_result
nalloc_bitmap_plane_prepare(const nalloc_geometry_layout *layout,
                            nalloc_page_id anchor, nalloc_owner_token owner,
                            const nalloc_vm_backend *backend,
                            nalloc_bitmap_plane_records *records) {
  nalloc_geometry_slab_commit_location local_location;
  nalloc_geometry_slab_commit_location remote_location;
  if (records == NULL ||
      !nalloc_geometry_layout_try_slab_commit_location(
          layout, NALLOC_GEOMETRY_REGION_LOCAL, anchor, &local_location) ||
      !nalloc_geometry_layout_try_slab_commit_location(
          layout, NALLOC_GEOMETRY_REGION_REMOTE, anchor, &remote_location)) {
    return nalloc_bitmap_plane_invalid_result();
  }
  nalloc_metadata_transaction_result result = nalloc_metadata_deep_page_ensure(
      layout, &local_location, owner, backend,
      nalloc_bitmap_plane_local_page_initialize, NULL);
  if (result.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return result;
  }
  result = nalloc_metadata_deep_page_ensure(
      layout, &remote_location, owner, backend,
      nalloc_bitmap_plane_remote_page_initialize, NULL);
  if (result.outcome == NALLOC_METADATA_TRANSACTION_READY) {
    const nalloc_bitmap_plane_records candidate = {
        // NOLINTBEGIN(performance-no-int-to-ptr)
        .local = (nalloc_local_bitmap *)local_location.record,
        .remote = (nalloc_remote_bitmap *)remote_location.record,
        // NOLINTEND(performance-no-int-to-ptr)
    };
    *records = candidate;
  }
  return result;
}

bool nalloc_bitmap_plane_resolve(const nalloc_geometry_layout *layout,
                                 nalloc_page_id anchor,
                                 nalloc_bitmap_plane_records *records) {
  nalloc_geometry_slab_commit_location local_location;
  nalloc_geometry_slab_commit_location remote_location;
  if (records == NULL ||
      !nalloc_geometry_layout_try_slab_commit_location(
          layout, NALLOC_GEOMETRY_REGION_LOCAL, anchor, &local_location) ||
      !nalloc_metadata_deep_page_is_ready(&local_location) ||
      !nalloc_geometry_layout_try_slab_commit_location(
          layout, NALLOC_GEOMETRY_REGION_REMOTE, anchor, &remote_location) ||
      !nalloc_metadata_deep_page_is_ready(&remote_location)) {
    return false;
  }
  const nalloc_bitmap_plane_records candidate = {
      // NOLINTBEGIN(performance-no-int-to-ptr)
      .local = (nalloc_local_bitmap *)local_location.record,
      .remote = (nalloc_remote_bitmap *)remote_location.record,
      // NOLINTEND(performance-no-int-to-ptr)
  };
  *records = candidate;
  return true;
}
