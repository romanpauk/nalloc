#include "nalloc/internal/descriptor_span.h"

#include <string.h>

#include "nalloc/internal/metadata_plane.h"

#define NALLOC_CHUNK_DESCRIPTOR_BYTES                                          \
  ((size_t)(NALLOC_CHUNK_PAGES * NALLOC_DESCRIPTOR_BYTES))

_Static_assert(NALLOC_CHUNK_DESCRIPTOR_BYTES == NALLOC_MIN_PAGE_SIZE,
               "one chunk of descriptors occupies one minimum metadata page");

typedef struct {
  nalloc_page_descriptor *first;
  uintptr_t first_address;
  uint16_t first_local;
  uint16_t valid_chunk_pages;
} nalloc_descriptor_span_location;

static bool
nalloc_descriptor_layout_is_valid(const nalloc_geometry_layout *layout) {
  return layout != NULL && nalloc_size_is_power_of_two(layout->page_size) &&
         layout->page_size >= NALLOC_CHUNK_DESCRIPTOR_BYTES &&
         layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] != 0U &&
         layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] % layout->page_size ==
             0U &&
         layout->geometry.page_count != 0U &&
         layout->geometry.chunk_count != 0U &&
         layout->geometry.descriptor_base ==
             layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] &&
         layout->geometry.descriptor_bytes <= SIZE_MAX &&
         layout->usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] >=
             (size_t)layout->geometry.descriptor_bytes;
}

static uint16_t
nalloc_descriptor_chunk_valid_pages(const nalloc_geometry_layout *layout,
                                    nalloc_chunk_id chunk) {
  const uint32_t first = chunk.value << NALLOC_CHUNK_PAGE_SHIFT;
  const uint32_t remaining = layout->geometry.page_count - first;
  return remaining < NALLOC_CHUNK_PAGES ? (uint16_t)remaining
                                        : (uint16_t)NALLOC_CHUNK_PAGES;
}

static bool nalloc_descriptor_span_location_checked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    uint16_t page_count, nalloc_descriptor_span_location *location) {
  if (!nalloc_descriptor_layout_is_valid(layout) || location == NULL ||
      !nalloc_page_id_is_valid(first_page) || page_count == 0U ||
      page_count > NALLOC_DESCRIPTOR_SPAN_CAPACITY ||
      first_page.value >= layout->geometry.page_count ||
      page_count > layout->geometry.page_count - first_page.value) {
    return false;
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(first_page);
  const nalloc_chunk_page_id local =
      nalloc_geometry_page_in_chunk_unchecked(first_page);
  const uint16_t valid_pages =
      nalloc_descriptor_chunk_valid_pages(layout, chunk);
  if (page_count > (uint16_t)(valid_pages - local.value)) {
    return false;
  }
  uintptr_t first_address = 0U;
  const nalloc_page_id last_page =
      nalloc_page_id_make(first_page.value + page_count - UINT16_C(1));
  uintptr_t last_address = 0U;
  if (!nalloc_geometry_descriptor_checked(&layout->geometry, first_page,
                                          &first_address) ||
      !nalloc_geometry_descriptor_checked(&layout->geometry, last_page,
                                          &last_address) ||
      (first_address & ~((uintptr_t)layout->page_size - (uintptr_t)1U)) !=
          (last_address & ~((uintptr_t)layout->page_size - (uintptr_t)1U))) {
    return false;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  location->first = (nalloc_page_descriptor *)first_address;
  location->first_address = first_address;
  location->first_local = local.value;
  location->valid_chunk_pages = valid_pages;
  return true;
}

static bool nalloc_descriptor_span_descriptor_matches(
    const nalloc_descriptor_span_location *location, nalloc_page_id first_page,
    uint16_t page_count, nalloc_page_descriptor descriptor) {
  if (location == NULL || !nalloc_page_descriptor_is_canonical(descriptor)) {
    return false;
  }
  switch (nalloc_page_descriptor_kind(descriptor)) {
  case NALLOC_PAGE_KIND_SLAB:
    return nalloc_page_descriptor_slab_anchor(descriptor).value ==
           location->first_local;
  case NALLOC_PAGE_KIND_PAGE_RUN:
    return nalloc_page_descriptor_span_anchor(descriptor).value ==
               first_page.value &&
           nalloc_page_descriptor_span_page_count(descriptor) == page_count;
  default:
    return false;
  }
}

bool nalloc_descriptor_span_is_valid(const nalloc_geometry_layout *layout,
                                     nalloc_page_id first_page,
                                     uint16_t page_count,
                                     nalloc_page_descriptor descriptor) {
  nalloc_descriptor_span_location location;
  return nalloc_descriptor_span_location_checked(layout, first_page, page_count,
                                                 &location) &&
         nalloc_descriptor_span_descriptor_matches(&location, first_page,
                                                   page_count, descriptor);
}

// Callback dimensions are fixed by nalloc_metadata_initializer_fn.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status nalloc_descriptor_page_initialize(void *context,
                                                          uintptr_t address,
                                                          size_t bytes) {
  (void)context;
  if (address == 0U || bytes == 0U || bytes % NALLOC_DESCRIPTOR_BYTES != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  memset((void *)address, 0, bytes);
  return NALLOC_VM_OK;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_metadata_transaction_result nalloc_descriptor_span_prepare(
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_owner_token owner, nalloc_page_id first_page, uint16_t page_count) {
  nalloc_descriptor_span_location location;
  if (!nalloc_descriptor_span_location_checked(layout, first_page, page_count,
                                               &location) ||
      !nalloc_owner_token_is_valid(owner) ||
      !nalloc_vm_backend_is_complete(backend)) {
    return (nalloc_metadata_transaction_result){
        .outcome = NALLOC_METADATA_TRANSACTION_INVALID,
        .operation_status = NALLOC_VM_INVALID_ARGUMENT,
    };
  }
  return nalloc_metadata_page_ensure(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     location.first_address, owner, backend,
                                     nalloc_descriptor_page_initialize, NULL);
}

bool nalloc_descriptor_span_publish_checked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    uint16_t page_count, nalloc_page_descriptor descriptor) {
  nalloc_descriptor_span_location location;
  if (!nalloc_descriptor_span_location_checked(layout, first_page, page_count,
                                               &location) ||
      !nalloc_descriptor_span_descriptor_matches(&location, first_page,
                                                 page_count, descriptor)) {
    return false;
  }
  for (uint16_t page = 0U; page < page_count; ++page) {
    if (nalloc_page_descriptor_raw(location.first[page]) !=
        NALLOC_PAGE_KIND_UNUSED) {
      return false;
    }
  }
  for (uint16_t page = 0U; page < page_count; ++page) {
    location.first[page] = descriptor;
  }
  return true;
}

bool nalloc_descriptor_span_retire_checked(const nalloc_geometry_layout *layout,
                                           nalloc_page_id first_page,
                                           uint16_t page_count,
                                           nalloc_page_descriptor expected) {
  nalloc_descriptor_span_location location;
  if (!nalloc_descriptor_span_location_checked(layout, first_page, page_count,
                                               &location) ||
      !nalloc_descriptor_span_descriptor_matches(&location, first_page,
                                                 page_count, expected)) {
    return false;
  }
  for (uint16_t page = 0U; page < page_count; ++page) {
    if (nalloc_page_descriptor_raw(location.first[page]) !=
        nalloc_page_descriptor_raw(expected)) {
      return false;
    }
  }
  for (uint16_t page = 0U; page < page_count; ++page) {
    location.first[page] = nalloc_page_descriptor_unused();
  }
  return true;
}

static bool nalloc_descriptor_chunk_location_checked(
    const nalloc_geometry_layout *layout, nalloc_chunk_id chunk,
    nalloc_descriptor_span_location *location) {
  nalloc_page_id first = nalloc_page_id_invalid();
  return nalloc_descriptor_layout_is_valid(layout) && location != NULL &&
         nalloc_chunk_id_is_valid(chunk) &&
         nalloc_geometry_chunk_first_page_checked(&layout->geometry, chunk,
                                                  &first) &&
         nalloc_descriptor_span_location_checked(
             layout, first, nalloc_descriptor_chunk_valid_pages(layout, chunk),
             location);
}

bool nalloc_descriptor_chunk_is_unused(const nalloc_geometry_layout *layout,
                                       nalloc_chunk_id chunk) {
  nalloc_descriptor_span_location location;
  if (!nalloc_descriptor_chunk_location_checked(layout, chunk, &location)) {
    return false;
  }
  for (uint16_t page = 0U; page < location.valid_chunk_pages; ++page) {
    if (nalloc_page_descriptor_raw(location.first[page]) !=
        NALLOC_PAGE_KIND_UNUSED) {
      return false;
    }
  }
  return true;
}

bool nalloc_descriptor_chunk_is_canonical(const nalloc_geometry_layout *layout,
                                          nalloc_chunk_id chunk) {
  nalloc_descriptor_span_location location;
  if (!nalloc_descriptor_chunk_location_checked(layout, chunk, &location)) {
    return false;
  }
  const uint32_t chunk_first = chunk.value << NALLOC_CHUNK_PAGE_SHIFT;
  for (uint16_t page = 0U; page < location.valid_chunk_pages; ++page) {
    const nalloc_page_descriptor descriptor = location.first[page];
    if (!nalloc_page_descriptor_is_canonical(descriptor)) {
      return false;
    }
    switch (nalloc_page_descriptor_kind(descriptor)) {
    case NALLOC_PAGE_KIND_UNUSED:
      break;
    case NALLOC_PAGE_KIND_SLAB: {
      const uint16_t anchor =
          nalloc_page_descriptor_slab_anchor(descriptor).value;
      if (anchor > page || anchor >= location.valid_chunk_pages ||
          nalloc_page_descriptor_raw(location.first[anchor]) !=
              nalloc_page_descriptor_raw(descriptor)) {
        return false;
      }
      break;
    }
    case NALLOC_PAGE_KIND_PAGE_RUN: {
      const uint32_t anchor =
          nalloc_page_descriptor_span_anchor(descriptor).value;
      const uint32_t count = nalloc_page_descriptor_span_page_count(descriptor);
      if (anchor < chunk_first || anchor >= chunk_first + page + UINT32_C(1) ||
          count > chunk_first + location.valid_chunk_pages - anchor ||
          page >= anchor - chunk_first + count ||
          nalloc_page_descriptor_raw(location.first[anchor - chunk_first]) !=
              nalloc_page_descriptor_raw(descriptor)) {
        return false;
      }
      if (page == anchor - chunk_first) {
        for (uint32_t span_page = 0U; span_page < count; ++span_page) {
          if (nalloc_page_descriptor_raw(location.first[page + span_page]) !=
              nalloc_page_descriptor_raw(descriptor)) {
            return false;
          }
        }
      }
      break;
    }
    default:
      return false;
    }
  }
  return true;
}
