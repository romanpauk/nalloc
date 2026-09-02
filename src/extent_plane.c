#include "nalloc/internal/extent_plane.h"

#include "nalloc/internal/metadata_plane.h"

static nalloc_metadata_transaction_result
nalloc_extent_plane_invalid_transaction(void) {
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

static bool
nalloc_extent_plane_anchor_is_valid(const nalloc_geometry_layout *layout,
                                    nalloc_page_id anchor) {
  const uint32_t expected_chunks =
      layout != NULL
          ? (layout->geometry.page_count >> NALLOC_CHUNK_PAGE_SHIFT) +
                ((layout->geometry.page_count & (NALLOC_CHUNK_PAGES - 1U)) != 0U
                     ? UINT32_C(1)
                     : UINT32_C(0))
          : 0U;
  if (layout == NULL || layout->page_size != NALLOC_EXTENT_PAGE_BYTES ||
      layout->geometry.page_shift != NALLOC_EXTENT_PAGE_SHIFT ||
      !nalloc_page_id_is_valid(anchor) ||
      anchor.value >= layout->geometry.page_count ||
      layout->ordinary_chunk_count == 0U ||
      layout->geometry.chunk_count != expected_chunks ||
      layout->ordinary_chunk_count >= layout->geometry.chunk_count ||
      nalloc_geometry_page_in_chunk(anchor).value != 0U) {
    return false;
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(anchor);
  return chunk.value >= layout->ordinary_chunk_count &&
         chunk.value < layout->geometry.chunk_count;
}

// Callback parameters retain the VM initializer ABI.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status nalloc_extent_plane_page_initialize(void *context,
                                                            uintptr_t address,
                                                            size_t bytes) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  (void)context;
  if (bytes % sizeof(nalloc_extent_head_record) != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_extent_head_record *const records =
      (nalloc_extent_head_record *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_extent_head_array_initialize(
             records, bytes / sizeof(nalloc_extent_head_record))
             ? NALLOC_VM_OK
             : NALLOC_VM_UNSUPPORTED;
}

nalloc_metadata_transaction_result
nalloc_extent_plane_prepare(const nalloc_geometry_layout *layout,
                            nalloc_page_id anchor, nalloc_owner_token claimant,
                            const nalloc_vm_backend *backend,
                            nalloc_extent_head_record **record) {
  nalloc_geometry_page_range_commit_location location;
  if (record == NULL || !nalloc_extent_plane_anchor_is_valid(layout, anchor) ||
      !nalloc_geometry_layout_try_page_range_commit_location(layout, anchor,
                                                             &location)) {
    return nalloc_extent_plane_invalid_transaction();
  }
  const nalloc_metadata_transaction_result transaction =
      nalloc_metadata_deep_page_ensure(layout, &location, claimant, backend,
                                       nalloc_extent_plane_page_initialize,
                                       NULL);
  if (transaction.outcome == NALLOC_METADATA_TRANSACTION_READY) {
    // NOLINTBEGIN(performance-no-int-to-ptr)
    *record = (nalloc_extent_head_record *)location.record;
    // NOLINTEND(performance-no-int-to-ptr)
  }
  return transaction;
}

bool nalloc_extent_plane_resolve(const nalloc_geometry_layout *layout,
                                 nalloc_page_id anchor,
                                 nalloc_extent_head_record **record) {
  nalloc_geometry_page_range_commit_location location;
  if (record == NULL || !nalloc_extent_plane_anchor_is_valid(layout, anchor) ||
      !nalloc_geometry_layout_try_page_range_commit_location(layout, anchor,
                                                             &location) ||
      !nalloc_metadata_deep_page_is_ready(&location)) {
    return false;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *record = (nalloc_extent_head_record *)location.record;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}
