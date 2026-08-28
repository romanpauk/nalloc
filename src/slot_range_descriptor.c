#include "nalloc/internal/slot_range_descriptor.h"

#include "nalloc/internal/metadata_plane.h"

static bool nalloc_slot_range_is_bounded(const nalloc_geometry_layout *layout,
                                         nalloc_page_id first_page,
                                         uint32_t slot_count) {
  if (layout == NULL || !nalloc_page_id_is_valid(first_page) ||
      first_page.value >= layout->geometry.page_count || slot_count == 0U ||
      slot_count > NALLOC_SLAB_CURSOR_SLOT_COUNT_MAX ||
      slot_count > layout->geometry.page_count - first_page.value) {
    return false;
  }
  return true;
}

bool nalloc_slot_range_is_retained(const nalloc_geometry_layout *layout,
                                   nalloc_page_id first_page,
                                   uint32_t slot_count) {
  uintptr_t address = 0U;
  if (!nalloc_slot_range_is_bounded(layout, first_page, slot_count) ||
      !nalloc_geometry_try_descriptor(&layout->geometry, first_page,
                                      &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     address)) {
    return false;
  }
  for (uint32_t page = 0U; page < slot_count; ++page) {
    const nalloc_page_id current = nalloc_page_id_make(first_page.value + page);
    uintptr_t current_address = 0U;
    if (!nalloc_geometry_try_descriptor(&layout->geometry, current,
                                        &current_address) ||
        !nalloc_metadata_page_is_ready(
            layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR, current_address) ||
        nalloc_page_descriptor_raw(*nalloc_slot_range_descriptor_record(
            layout, current)) != NALLOC_PAGE_KIND_RETAINED) {
      return false;
    }
  }
  return true;
}

bool nalloc_slot_range_descriptor_is_valid(const nalloc_geometry_layout *layout,
                                           nalloc_page_id first_page,
                                           nalloc_page_descriptor descriptor) {
  const uint32_t count =
      nalloc_page_descriptor_slot_range_slot_count(descriptor);
  return nalloc_page_descriptor_is_canonical(descriptor) &&
         nalloc_page_descriptor_kind(descriptor) ==
             NALLOC_PAGE_KIND_SLOT_RANGE &&
         nalloc_slot_range_is_bounded(layout, first_page, count) &&
         nalloc_page_descriptor_slot_range_requested_size(descriptor) <=
             (uint64_t)count * layout->page_size &&
         (nalloc_page_descriptor_slot_range_flags(descriptor) &
          NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED) != 0U;
}

bool nalloc_slot_range_descriptor_resolve(const nalloc_geometry_layout *layout,
                                          nalloc_page_id first_page,
                                          nalloc_page_descriptor *descriptor) {
  uintptr_t address = 0U;
  if (layout == NULL || descriptor == NULL ||
      !nalloc_geometry_try_descriptor(&layout->geometry, first_page,
                                      &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     address)) {
    return false;
  }
  const nalloc_page_descriptor observed =
      *nalloc_slot_range_descriptor_record(layout, first_page);
  if (!nalloc_slot_range_descriptor_is_valid(layout, first_page, observed)) {
    return false;
  }
  *descriptor = observed;
  return true;
}

bool nalloc_slot_range_descriptor_try_retire(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    nalloc_page_descriptor expected) {
  nalloc_page_descriptor observed;
  if (!nalloc_slot_range_descriptor_resolve(layout, first_page, &observed) ||
      nalloc_page_descriptor_raw(observed) !=
          nalloc_page_descriptor_raw(expected)) {
    return false;
  }
  nalloc_slot_range_descriptor_retire(layout, first_page);
  return true;
}
