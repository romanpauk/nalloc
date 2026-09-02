#include "nalloc/internal/extent_descriptor.h"

#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/metadata_plane.h"

typedef struct {
  nalloc_page_descriptor *first;
  uint32_t page_count;
} nalloc_extent_descriptor_range;

static bool
nalloc_extent_descriptor_layout_is_valid(const nalloc_geometry_layout *layout) {
  const uint32_t expected_chunks =
      layout != NULL
          ? (layout->geometry.page_count >> NALLOC_CHUNK_PAGE_SHIFT) +
                ((layout->geometry.page_count & (NALLOC_CHUNK_PAGES - 1U)) != 0U
                     ? UINT32_C(1)
                     : UINT32_C(0))
          : 0U;
  size_t expected_descriptor_bytes = 0U;
  return layout != NULL && layout->page_size == NALLOC_EXTENT_PAGE_BYTES &&
         layout->geometry.page_shift == NALLOC_EXTENT_PAGE_SHIFT &&
         layout->geometry.page_count != 0U &&
         layout->geometry.chunk_count != 0U &&
         layout->geometry.chunk_count == expected_chunks &&
         layout->ordinary_chunk_count != 0U &&
         layout->ordinary_chunk_count < layout->geometry.chunk_count &&
         layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] != 0U &&
         layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] % layout->page_size ==
             0U &&
         layout->geometry.descriptor_base ==
             layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] &&
         layout->geometry.descriptor_bytes <= SIZE_MAX &&
         nalloc_size_try_multiply((size_t)layout->geometry.page_count,
                                  NALLOC_DESCRIPTOR_BYTES,
                                  &expected_descriptor_bytes) &&
         (size_t)layout->geometry.descriptor_bytes ==
             expected_descriptor_bytes &&
         layout->usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] >=
             (size_t)layout->geometry.descriptor_bytes;
}

static bool
nalloc_extent_descriptor_try_range(const nalloc_geometry_layout *layout,
                                   nalloc_page_id anchor, uint32_t page_count,
                                   nalloc_extent_descriptor_range *range) {
  if (!nalloc_extent_descriptor_layout_is_valid(layout) || range == NULL ||
      !nalloc_page_id_is_valid(anchor) || page_count == 0U ||
      page_count > NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX ||
      anchor.value >= layout->geometry.page_count ||
      page_count > layout->geometry.page_count - anchor.value ||
      nalloc_geometry_page_in_chunk(anchor).value != 0U ||
      nalloc_geometry_chunk_id(anchor).value < layout->ordinary_chunk_count) {
    return false;
  }
  const nalloc_page_id last =
      nalloc_page_id_make(anchor.value + page_count - UINT32_C(1));
  uintptr_t first_address = 0U;
  uintptr_t last_address = 0U;
  if (!nalloc_geometry_try_descriptor(&layout->geometry, anchor,
                                      &first_address) ||
      !nalloc_geometry_try_descriptor(&layout->geometry, last, &last_address) ||
      first_address > last_address ||
      last_address - first_address !=
          (uintptr_t)(page_count - UINT32_C(1)) * NALLOC_DESCRIPTOR_BYTES) {
    return false;
  }
  *range = (nalloc_extent_descriptor_range){
      // NOLINTBEGIN(performance-no-int-to-ptr)
      .first = (nalloc_page_descriptor *)first_address,
      // NOLINTEND(performance-no-int-to-ptr)
      .page_count = page_count,
  };
  return true;
}

static bool
nalloc_extent_descriptor_matches(nalloc_page_id anchor,
                                 nalloc_page_descriptor descriptor) {
  return nalloc_page_descriptor_is_canonical(descriptor) &&
         nalloc_page_descriptor_kind(descriptor) == NALLOC_PAGE_KIND_EXTENT &&
         nalloc_page_descriptor_span_anchor(descriptor).value == anchor.value;
}

bool nalloc_extent_descriptor_range_is_valid(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, nalloc_page_descriptor descriptor) {
  nalloc_extent_descriptor_range range;
  return nalloc_extent_descriptor_try_range(layout, anchor, page_count,
                                            &range) &&
         nalloc_extent_descriptor_matches(anchor, descriptor);
}

static nalloc_metadata_transaction_result
nalloc_extent_descriptor_invalid_transaction(void) {
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

nalloc_metadata_transaction_result nalloc_extent_descriptor_prepare(
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_owner_token claimant, nalloc_page_id anchor, uint32_t page_count) {
  nalloc_extent_descriptor_range range;
  if (!nalloc_extent_descriptor_try_range(layout, anchor, page_count, &range) ||
      !nalloc_owner_token_is_valid(claimant) ||
      !nalloc_vm_backend_is_complete(backend)) {
    return nalloc_extent_descriptor_invalid_transaction();
  }
  uint32_t completed = 0U;
  while (completed < page_count) {
    const uint32_t remaining = page_count - completed;
    const uint16_t chunk_pages = remaining < NALLOC_CHUNK_PAGES
                                     ? (uint16_t)remaining
                                     : (uint16_t)NALLOC_CHUNK_PAGES;
    const nalloc_metadata_transaction_result transaction =
        nalloc_descriptor_span_prepare(
            layout, backend, claimant,
            nalloc_page_id_make(anchor.value + completed), chunk_pages);
    if (transaction.outcome != NALLOC_METADATA_TRANSACTION_READY) {
      return transaction;
    }
    completed += chunk_pages;
  }
  return (nalloc_metadata_transaction_result){
      .outcome = NALLOC_METADATA_TRANSACTION_READY,
      .operation_status = NALLOC_VM_OK,
  };
}

bool nalloc_extent_descriptor_resolve_live(const nalloc_geometry_layout *layout,
                                           nalloc_page_id page,
                                           nalloc_page_descriptor *descriptor) {
  if (!nalloc_extent_descriptor_layout_is_valid(layout) || descriptor == NULL ||
      !nalloc_page_id_is_valid(page) ||
      page.value >= layout->geometry.page_count ||
      nalloc_geometry_chunk_id(page).value < layout->ordinary_chunk_count) {
    return false;
  }
  uintptr_t address = 0U;
  if (!nalloc_geometry_try_descriptor(&layout->geometry, page, &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     address)) {
    return false;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor observed = *(nalloc_page_descriptor *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  if (!nalloc_page_descriptor_is_canonical(observed) ||
      nalloc_page_descriptor_kind(observed) != NALLOC_PAGE_KIND_EXTENT) {
    return false;
  }
  *descriptor = observed;
  return true;
}

bool nalloc_extent_descriptor_try_free_state(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, nalloc_descriptor_span_free_state *state) {
  nalloc_extent_descriptor_range range;
  if (state == NULL ||
      !nalloc_extent_descriptor_try_range(layout, anchor, page_count, &range)) {
    return false;
  }
  bool has_fresh = false;
  bool has_retained = false;
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    const uint64_t bits = nalloc_page_descriptor_raw(range.first[page]);
    if (bits == NALLOC_PAGE_KIND_UNUSED) {
      has_fresh = true;
    } else if (bits == NALLOC_PAGE_KIND_RETAINED) {
      has_retained = true;
    } else {
      return false;
    }
  }
  *state = has_fresh && has_retained
               ? NALLOC_DESCRIPTOR_SPAN_MIXED
               : (has_retained ? NALLOC_DESCRIPTOR_SPAN_RETAINED
                               : NALLOC_DESCRIPTOR_SPAN_FRESH);
  return true;
}

bool nalloc_extent_descriptor_try_free_prefix(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, uint32_t retained_pages) {
  nalloc_extent_descriptor_range range;
  if (!nalloc_extent_descriptor_try_range(layout, anchor, page_count, &range) ||
      retained_pages > NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX) {
    return false;
  }
  const uint32_t retained =
      retained_pages < page_count ? retained_pages : page_count;
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    const uint64_t expected =
        page < retained ? NALLOC_PAGE_KIND_RETAINED : NALLOC_PAGE_KIND_UNUSED;
    if (nalloc_page_descriptor_raw(range.first[page]) != expected) {
      return false;
    }
  }
  return true;
}

static bool nalloc_extent_descriptor_replace_free_prefix(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, uint32_t retained_pages,
    nalloc_page_descriptor replacement) {
  nalloc_extent_descriptor_range range;
  if (!nalloc_extent_descriptor_try_range(layout, anchor, page_count, &range) ||
      retained_pages == 0U || retained_pages > page_count) {
    return false;
  }
  for (uint32_t page = 0U; page < page_count; ++page) {
    range.first[page] = replacement;
  }
  return true;
}

bool nalloc_extent_descriptor_finish_decommit(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, uint32_t retained_pages) {
  const nalloc_page_descriptor unused = nalloc_page_descriptor_unused();
  return nalloc_extent_descriptor_replace_free_prefix(
      layout, anchor, page_count, retained_pages, unused);
}

bool nalloc_extent_descriptor_abort_decommit(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count, uint32_t retained_pages) {
  const nalloc_page_descriptor quarantined =
      nalloc_page_descriptor_quarantined();
  return nalloc_extent_descriptor_replace_free_prefix(
      layout, anchor, page_count, retained_pages, quarantined);
}

bool nalloc_extent_descriptor_try_mark_retained(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count) {
  nalloc_extent_descriptor_range range;
  if (!nalloc_extent_descriptor_try_range(layout, anchor, page_count, &range)) {
    return false;
  }
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    if (!nalloc_page_descriptor_is_free(range.first[page])) {
      return false;
    }
  }
  const nalloc_page_descriptor retained = nalloc_page_descriptor_retained();
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    range.first[page] = retained;
  }
  return true;
}

bool nalloc_extent_descriptor_try_publish(const nalloc_geometry_layout *layout,
                                          nalloc_page_id anchor,
                                          uint32_t page_count,
                                          nalloc_page_descriptor descriptor) {
  nalloc_extent_descriptor_range range;
  if (!nalloc_extent_descriptor_try_range(layout, anchor, page_count, &range) ||
      !nalloc_extent_descriptor_matches(anchor, descriptor)) {
    return false;
  }
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    if (!nalloc_page_descriptor_is_free(range.first[page])) {
      return false;
    }
  }
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    range.first[page] = descriptor;
  }
  return true;
}

bool nalloc_extent_descriptor_try_retire(const nalloc_geometry_layout *layout,
                                         nalloc_page_id anchor,
                                         uint32_t page_count,
                                         nalloc_page_descriptor expected) {
  nalloc_extent_descriptor_range range;
  if (!nalloc_extent_descriptor_try_range(layout, anchor, page_count, &range) ||
      !nalloc_extent_descriptor_matches(anchor, expected)) {
    return false;
  }
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    if (nalloc_page_descriptor_raw(range.first[page]) !=
        nalloc_page_descriptor_raw(expected)) {
      return false;
    }
  }
  const nalloc_page_descriptor replacement =
      (nalloc_page_descriptor_span_flags(expected) &
       NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED) != 0U
          ? nalloc_page_descriptor_retained()
          : nalloc_page_descriptor_unused();
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    range.first[page] = replacement;
  }
  return true;
}

bool nalloc_extent_descriptor_try_quarantine(
    const nalloc_geometry_layout *layout, nalloc_page_id anchor,
    uint32_t page_count) {
  nalloc_extent_descriptor_range range;
  if (!nalloc_extent_descriptor_try_range(layout, anchor, page_count, &range)) {
    return false;
  }
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    if (!nalloc_page_descriptor_is_free(range.first[page])) {
      return false;
    }
  }
  const nalloc_page_descriptor quarantined =
      nalloc_page_descriptor_quarantined();
  for (uint32_t page = 0U; page < range.page_count; ++page) {
    range.first[page] = quarantined;
  }
  return true;
}
