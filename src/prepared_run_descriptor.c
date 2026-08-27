#include "nalloc/internal/prepared_run_descriptor.h"

#include "nalloc/internal/metadata_plane.h"

static nalloc_page_descriptor *
nalloc_prepared_run_descriptor_record(const nalloc_geometry_layout *layout,
                                      nalloc_page_id page) {
  const uintptr_t address =
      nalloc_geometry_descriptor_unchecked(&layout->geometry, page);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_page_descriptor *)address;
}

static bool
nalloc_prepared_run_range_is_bounded(const nalloc_geometry_layout *layout,
                                     nalloc_page_id first_page,
                                     uint32_t page_count) {
  if (layout == NULL || !nalloc_page_id_is_valid(first_page) ||
      first_page.value >= layout->geometry.page_count || page_count == 0U ||
      page_count > NALLOC_PREPARED_RUN_PAGE_COUNT_MAX ||
      page_count > layout->geometry.page_count - first_page.value) {
    return false;
  }
  return true;
}

bool nalloc_prepared_run_range_is_retained(const nalloc_geometry_layout *layout,
                                           nalloc_page_id first_page,
                                           uint32_t page_count) {
  uintptr_t address = 0U;
  if (!nalloc_prepared_run_range_is_bounded(layout, first_page, page_count) ||
      !nalloc_geometry_descriptor_checked(&layout->geometry, first_page,
                                          &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     address)) {
    return false;
  }
  for (uint32_t page = 0U; page < page_count; ++page) {
    const nalloc_page_id current = nalloc_page_id_make(first_page.value + page);
    uintptr_t current_address = 0U;
    if (!nalloc_geometry_descriptor_checked(&layout->geometry, current,
                                            &current_address) ||
        !nalloc_metadata_page_is_ready(
            layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR, current_address) ||
        nalloc_page_descriptor_raw(*nalloc_prepared_run_descriptor_record(
            layout, current)) != NALLOC_PAGE_KIND_RETAINED) {
      return false;
    }
  }
  return true;
}

bool nalloc_prepared_run_descriptor_resolve(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    nalloc_page_descriptor *descriptor) {
  uintptr_t address = 0U;
  if (layout == NULL || descriptor == NULL ||
      !nalloc_geometry_descriptor_checked(&layout->geometry, first_page,
                                          &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     address)) {
    return false;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  const nalloc_page_descriptor observed = *(nalloc_page_descriptor *)address;
  const uint32_t count =
      nalloc_page_descriptor_prepared_run_page_count(observed);
  if (!nalloc_page_descriptor_is_canonical(observed) ||
      nalloc_page_descriptor_kind(observed) != NALLOC_PAGE_KIND_PREPARED_RUN ||
      !nalloc_prepared_run_range_is_bounded(layout, first_page, count) ||
      nalloc_page_descriptor_prepared_run_requested_size(observed) >
          (uint64_t)count * layout->page_size ||
      (nalloc_page_descriptor_prepared_run_flags(observed) &
       NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED) == 0U) {
    return false;
  }
  *descriptor = observed;
  return true;
}

bool nalloc_prepared_run_descriptor_retire_checked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    nalloc_page_descriptor expected) {
  nalloc_page_descriptor observed;
  if (!nalloc_prepared_run_descriptor_resolve(layout, first_page, &observed) ||
      nalloc_page_descriptor_raw(observed) !=
          nalloc_page_descriptor_raw(expected)) {
    return false;
  }
  *nalloc_prepared_run_descriptor_record(layout, first_page) =
      nalloc_page_descriptor_retained();
  return true;
}
