#include "nalloc/internal/manifest_plane.h"

#include "nalloc/internal/metadata_plane.h"

static nalloc_metadata_transaction_result
nalloc_manifest_plane_invalid_result(void) {
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

// Callback parameters retain the VM initializer ABI.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status nalloc_manifest_plane_page_initialize(void *context,
                                                              uintptr_t address,
                                                              size_t bytes) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  (void)context;
  if (bytes % NALLOC_OWNED_CHUNK_MANIFEST_BYTES != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_owned_chunk_manifest *const manifests =
      (nalloc_owned_chunk_manifest *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  const size_t count = bytes / NALLOC_OWNED_CHUNK_MANIFEST_BYTES;
  for (size_t index = 0U; index < count; ++index) {
    if (!nalloc_owned_chunk_manifest_initialize(&manifests[index])) {
      return NALLOC_VM_UNSUPPORTED;
    }
  }
  return NALLOC_VM_OK;
}

nalloc_metadata_transaction_result
nalloc_manifest_plane_prepare(const nalloc_geometry_layout *layout,
                              uint16_t slot, nalloc_owner_token owner,
                              const nalloc_vm_backend *backend,
                              nalloc_owned_chunk_manifest **manifest) {
  uintptr_t address = 0U;
  if (manifest == NULL ||
      !nalloc_geometry_layout_manifest_record_checked(layout, slot, &address)) {
    return nalloc_manifest_plane_invalid_result();
  }
  const nalloc_metadata_transaction_result result = nalloc_metadata_page_ensure(
      layout, NALLOC_GEOMETRY_REGION_MANIFEST, address, owner, backend,
      nalloc_manifest_plane_page_initialize, NULL);
  if (result.outcome == NALLOC_METADATA_TRANSACTION_READY) {
    // Target READY acquire-publishes every manifest in this native page.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    *manifest = (nalloc_owned_chunk_manifest *)address;
    // NOLINTEND(performance-no-int-to-ptr)
  }
  return result;
}

bool nalloc_manifest_plane_resolve(const nalloc_geometry_layout *layout,
                                   uint16_t slot,
                                   nalloc_owned_chunk_manifest **manifest) {
  uintptr_t address = 0U;
  if (manifest == NULL ||
      !nalloc_geometry_layout_manifest_record_checked(layout, slot, &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_MANIFEST,
                                     address)) {
    return false;
  }
  // The readiness acquire observations prove this exact record accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *manifest = (nalloc_owned_chunk_manifest *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}
