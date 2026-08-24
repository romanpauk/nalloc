#ifndef NALLOC_INTERNAL_GEOMETRY_H
#define NALLOC_INTERNAL_GEOMETRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/id.h"
#include "nalloc/internal/shadow.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_MIN_PAGE_SIZE ((size_t)UINT32_C(4096))
#define NALLOC_MAX_PAGE_COUNT UINT32_MAX

typedef uint8_t nalloc_geometry_profile;

#define NALLOC_GEOMETRY_G16 UINT8_C(0)
#define NALLOC_GEOMETRY_G4 UINT8_C(1)
#define NALLOC_GEOMETRY_G1 UINT8_C(2)
#define NALLOC_GEOMETRY_PROFILE_COUNT UINT8_C(3)

typedef struct {
  nalloc_geometry_profile profile;
  size_t page_size;
  uintptr_t user_base;
  uintptr_t descriptor_base;
} nalloc_geometry_config;

typedef struct {
  uintptr_t window_bytes;
  uintptr_t descriptor_bytes;
  uint32_t page_count;
  uint32_t chunk_count;
  unsigned int page_shift;
  nalloc_geometry_profile profile;
} nalloc_geometry_dimensions;

typedef struct {
  nalloc_shadow_mapper descriptors;
  uintptr_t user_base;
  uintptr_t descriptor_base;
  uintptr_t window_bytes;
  uintptr_t descriptor_bytes;
  uint32_t page_count;
  uint32_t chunk_count;
  unsigned int page_shift;
  nalloc_geometry_profile profile;
} nalloc_geometry;

const char *nalloc_geometry_profile_name(nalloc_geometry_profile profile);
bool nalloc_geometry_profile_target_bytes(nalloc_geometry_profile profile,
                                          uint64_t *target_bytes);
bool nalloc_geometry_dimensions_calculate(nalloc_geometry_profile profile,
                                          size_t page_size,
                                          nalloc_geometry_dimensions *result);
bool nalloc_geometry_configure(nalloc_geometry_config config,
                               nalloc_geometry *geometry);

static inline nalloc_page_id
nalloc_geometry_page_id_unchecked(const nalloc_geometry *geometry,
                                  uintptr_t address) {
  return nalloc_page_id_make(
      (uint32_t)((address - geometry->user_base) >> geometry->page_shift));
}

static inline bool
nalloc_geometry_page_id_checked(const nalloc_geometry *geometry,
                                uintptr_t address, nalloc_page_id *page_id) {
  if (geometry == NULL || page_id == NULL || address < geometry->user_base) {
    return false;
  }
  const uintptr_t offset = address - geometry->user_base;
  if (offset >= geometry->window_bytes) {
    return false;
  }
  *page_id = nalloc_geometry_page_id_unchecked(geometry, address);
  return nalloc_page_id_is_valid(*page_id);
}

static inline uintptr_t
nalloc_geometry_page_address_unchecked(const nalloc_geometry *geometry,
                                       nalloc_page_id page_id) {
  return geometry->user_base +
         ((uintptr_t)page_id.value << geometry->page_shift);
}

static inline bool
nalloc_geometry_page_address_checked(const nalloc_geometry *geometry,
                                     nalloc_page_id page_id,
                                     uintptr_t *address) {
  if (geometry == NULL || address == NULL ||
      !nalloc_page_id_is_valid(page_id) ||
      page_id.value >= geometry->page_count) {
    return false;
  }
  *address = nalloc_geometry_page_address_unchecked(geometry, page_id);
  return true;
}

static inline uintptr_t
nalloc_geometry_descriptor_unchecked(const nalloc_geometry *geometry,
                                     nalloc_page_id page_id) {
  return geometry->descriptor_base +
         (uintptr_t)page_id.value * (uintptr_t)NALLOC_DESCRIPTOR_BYTES;
}

static inline bool
nalloc_geometry_descriptor_checked(const nalloc_geometry *geometry,
                                   nalloc_page_id page_id,
                                   uintptr_t *descriptor) {
  if (geometry == NULL || descriptor == NULL ||
      !nalloc_page_id_is_valid(page_id) ||
      page_id.value >= geometry->page_count) {
    return false;
  }
  *descriptor = nalloc_geometry_descriptor_unchecked(geometry, page_id);
  return true;
}

static inline bool nalloc_geometry_descriptor_for_address_checked(
    const nalloc_geometry *geometry, uintptr_t address, uintptr_t *descriptor) {
  nalloc_page_id page_id = nalloc_page_id_invalid();
  return nalloc_geometry_page_id_checked(geometry, address, &page_id) &&
         nalloc_geometry_descriptor_checked(geometry, page_id, descriptor);
}

static inline nalloc_chunk_id
nalloc_geometry_chunk_id_unchecked(nalloc_page_id page_id) {
  return nalloc_chunk_id_make(page_id.value >> NALLOC_CHUNK_PAGE_SHIFT);
}

static inline nalloc_chunk_page_id
nalloc_geometry_page_in_chunk_unchecked(nalloc_page_id page_id) {
  return nalloc_chunk_page_id_make(
      (uint16_t)(page_id.value & (NALLOC_CHUNK_PAGES - 1U)));
}

static inline nalloc_page_id nalloc_geometry_page_id_in_same_chunk_unchecked(
    nalloc_page_id reference, nalloc_chunk_page_id page_in_chunk) {
  return nalloc_page_id_make((reference.value & ~(NALLOC_CHUNK_PAGES - 1U)) |
                             (uint32_t)page_in_chunk.value);
}

static inline bool nalloc_geometry_page_id_in_same_chunk_checked(
    const nalloc_geometry *geometry, nalloc_page_id reference,
    nalloc_chunk_page_id page_in_chunk, nalloc_page_id *page_id) {
  if (geometry == NULL || page_id == NULL ||
      !nalloc_page_id_is_valid(reference) ||
      reference.value >= geometry->page_count ||
      !nalloc_chunk_page_id_is_valid(page_in_chunk) ||
      page_in_chunk.value >= NALLOC_CHUNK_PAGES) {
    return false;
  }
  const nalloc_page_id result =
      nalloc_geometry_page_id_in_same_chunk_unchecked(reference, page_in_chunk);
  if (result.value >= geometry->page_count) {
    return false;
  }
  *page_id = result;
  return true;
}

static inline bool
nalloc_geometry_chunk_first_page_checked(const nalloc_geometry *geometry,
                                         nalloc_chunk_id chunk_id,
                                         nalloc_page_id *page_id) {
  if (geometry == NULL || page_id == NULL ||
      !nalloc_chunk_id_is_valid(chunk_id) ||
      chunk_id.value >= geometry->chunk_count) {
    return false;
  }
  *page_id = nalloc_page_id_make(chunk_id.value << NALLOC_CHUNK_PAGE_SHIFT);
  return page_id->value < geometry->page_count;
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif
