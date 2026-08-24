#include "nalloc/internal/registry_plane.h"

#include "nalloc/internal/metadata_plane.h"

static nalloc_metadata_transaction_result
nalloc_registry_plane_invalid_result(void) {
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

// Callback parameters retain the VM initializer ABI.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status nalloc_registry_plane_page_initialize(void *context,
                                                              uintptr_t address,
                                                              size_t bytes) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  (void)context;
  if (bytes % NALLOC_OWNER_REGISTRY_RECORD_BYTES != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_owner_registry_record *const records =
      (nalloc_owner_registry_record *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  const size_t count = bytes / NALLOC_OWNER_REGISTRY_RECORD_BYTES;
  for (size_t index = 0U; index < count; ++index) {
    if (!nalloc_owner_registry_initialize(&records[index])) {
      return NALLOC_VM_UNSUPPORTED;
    }
  }
  return NALLOC_VM_OK;
}

nalloc_metadata_transaction_result
nalloc_registry_plane_prepare(const nalloc_geometry_layout *layout,
                              uint16_t slot, nalloc_owner_token owner,
                              const nalloc_vm_backend *backend,
                              nalloc_owner_registry_record **record) {
  uintptr_t address = 0U;
  if (record == NULL ||
      !nalloc_geometry_layout_registry_record_checked(layout, slot, &address)) {
    return nalloc_registry_plane_invalid_result();
  }
  const nalloc_metadata_transaction_result result = nalloc_metadata_page_ensure(
      layout, NALLOC_GEOMETRY_REGION_REGISTRY, address, owner, backend,
      nalloc_registry_plane_page_initialize, NULL);
  if (result.outcome == NALLOC_METADATA_TRANSACTION_READY) {
    // Target READY acquire-publishes every registry record in this native page.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    *record = (nalloc_owner_registry_record *)address;
    // NOLINTEND(performance-no-int-to-ptr)
  }
  return result;
}

bool nalloc_registry_plane_resolve(const nalloc_geometry_layout *layout,
                                   uint16_t slot,
                                   nalloc_owner_registry_record **record) {
  uintptr_t address = 0U;
  if (record == NULL ||
      !nalloc_geometry_layout_registry_record_checked(layout, slot, &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_REGISTRY,
                                     address)) {
    return false;
  }
  // The readiness acquire observations prove this exact record accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *record = (nalloc_owner_registry_record *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}

bool nalloc_registry_plane_resolve_token(
    const nalloc_geometry_layout *layout, nalloc_owner_token token,
    nalloc_owner_registry_record **record) {
  uint16_t slot = 0U;
  uint32_t generation = 0U;
  if (!nalloc_owner_registry_token_decode(token, &slot, &generation)) {
    return false;
  }
  (void)generation;
  return nalloc_registry_plane_resolve(layout, slot, record);
}
