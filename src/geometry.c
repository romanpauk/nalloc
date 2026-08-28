#include "nalloc/internal/geometry.h"

#include <stddef.h>

static bool address_ranges_are_separate(uintptr_t first_base,
                                        uintptr_t first_bytes,
                                        uintptr_t second_base,
                                        uintptr_t second_bytes) {
  uintptr_t first_end = 0U;
  uintptr_t second_end = 0U;
  return nalloc_uintptr_try_add(first_base, first_bytes, &first_end) &&
         nalloc_uintptr_try_add(second_base, second_bytes, &second_end) &&
         !nalloc_uintptr_ranges_overlap(first_base, first_end, second_base,
                                        second_end);
}

bool nalloc_shadow_configure(nalloc_shadow_config config,
                             nalloc_shadow_mapper *mapper) {
  if (mapper == NULL) {
    return false;
  }
  *mapper = (nalloc_shadow_mapper){0};
  const unsigned int uintptr_bits = (unsigned int)(sizeof(uintptr_t) * 8U);
  if (config.granule_shift >= uintptr_bits || config.entry_bytes == 0U ||
      config.payload_bytes == 0U || config.payload_bytes > UINTPTR_MAX) {
    return false;
  }

  const uintptr_t granule_bytes = (uintptr_t)1U << config.granule_shift;
  if ((config.payload_base & (granule_bytes - 1U)) != 0U ||
      (uintptr_t)config.payload_bytes % granule_bytes != 0U) {
    return false;
  }

  const uintptr_t entry_count =
      (uintptr_t)config.payload_bytes >> config.granule_shift;
  uintptr_t shadow_bytes = 0U;
  if (!nalloc_uintptr_try_multiply(entry_count, (uintptr_t)config.entry_bytes,
                                   &shadow_bytes) ||
      !address_ranges_are_separate(config.payload_base,
                                   (uintptr_t)config.payload_bytes,
                                   config.shadow_base, shadow_bytes)) {
    return false;
  }

  mapper->payload_base = config.payload_base;
  mapper->payload_bytes = (uintptr_t)config.payload_bytes;
  mapper->shadow_base = config.shadow_base;
  mapper->shadow_bytes = shadow_bytes;
  mapper->entry_count = entry_count;
  mapper->entry_bytes = config.entry_bytes;
  mapper->granule_shift = config.granule_shift;
  return true;
}

const char *nalloc_geometry_profile_name(nalloc_geometry_profile profile) {
  switch (profile) {
  case NALLOC_GEOMETRY_G16:
    return "g16";
  case NALLOC_GEOMETRY_G4:
    return "g4";
  case NALLOC_GEOMETRY_G1:
    return "g1";
  default:
    return "invalid";
  }
}

bool nalloc_geometry_profile_target_bytes(nalloc_geometry_profile profile,
                                          uint64_t *target_bytes) {
  if (target_bytes == NULL) {
    return false;
  }
  switch (profile) {
  case NALLOC_GEOMETRY_G16:
    *target_bytes = UINT64_C(1) << 44U;
    return true;
  case NALLOC_GEOMETRY_G4:
    *target_bytes = UINT64_C(1) << 42U;
    return true;
  case NALLOC_GEOMETRY_G1:
    *target_bytes = UINT64_C(1) << 40U;
    return true;
  default:
    *target_bytes = 0U;
    return false;
  }
}

bool nalloc_geometry_dimensions_calculate(nalloc_geometry_profile profile,
                                          size_t page_size,
                                          nalloc_geometry_dimensions *result) {
  if (result == NULL) {
    return false;
  }
  *result = (nalloc_geometry_dimensions){0};
  uint64_t target_bytes = 0U;
  unsigned int page_shift = 0U;
  if (!nalloc_geometry_profile_target_bytes(profile, &target_bytes) ||
      page_size < NALLOC_MIN_PAGE_SIZE ||
      !nalloc_page_shift_from_size(page_size, &page_shift) ||
      target_bytes > UINTPTR_MAX || target_bytes < page_size) {
    return false;
  }

  uint64_t page_count_wide = target_bytes / page_size;
  if (page_count_wide > NALLOC_MAX_PAGE_COUNT) {
    page_count_wide = NALLOC_MAX_PAGE_COUNT;
  }
  const uint32_t page_count = (uint32_t)page_count_wide;
  result->window_bytes = (uintptr_t)page_count * (uintptr_t)page_size;
  result->descriptor_bytes =
      (uintptr_t)page_count * (uintptr_t)NALLOC_DESCRIPTOR_BYTES;
  result->page_count = page_count;
  result->chunk_count =
      page_count / NALLOC_CHUNK_PAGES +
      (page_count % NALLOC_CHUNK_PAGES != 0U ? UINT32_C(1) : UINT32_C(0));
  result->page_shift = page_shift;
  result->profile = profile;
  return true;
}

bool nalloc_geometry_configure(nalloc_geometry_config config,
                               nalloc_geometry *geometry) {
  if (geometry == NULL) {
    return false;
  }
  *geometry = (nalloc_geometry){0};
  nalloc_geometry_dimensions dimensions;
  if (!nalloc_geometry_dimensions_calculate(config.profile, config.page_size,
                                            &dimensions) ||
      (config.user_base & ((uintptr_t)config.page_size - 1U)) != 0U ||
      (config.descriptor_base & ((uintptr_t)config.page_size - 1U)) != 0U) {
    return false;
  }

  nalloc_shadow_mapper descriptors;
  const nalloc_shadow_config shadow_config = {
      .payload_base = config.user_base,
      .payload_bytes = (size_t)dimensions.window_bytes,
      .shadow_base = config.descriptor_base,
      .entry_bytes = NALLOC_DESCRIPTOR_BYTES,
      .granule_shift = dimensions.page_shift,
  };
  if (!nalloc_shadow_configure(shadow_config, &descriptors)) {
    return false;
  }

  geometry->descriptors = descriptors;
  geometry->user_base = config.user_base;
  geometry->descriptor_base = config.descriptor_base;
  geometry->window_bytes = dimensions.window_bytes;
  geometry->descriptor_bytes = dimensions.descriptor_bytes;
  geometry->page_count = dimensions.page_count;
  geometry->chunk_count = dimensions.chunk_count;
  geometry->page_shift = dimensions.page_shift;
  geometry->profile = config.profile;
  return true;
}
