#ifndef NALLOC_EXPERIMENTS_GEOMETRY_ARITHMETIC_H
#define NALLOC_EXPERIMENTS_GEOMETRY_ARITHMETIC_H

#include <stdbool.h>
#include <stdint.h>

#define NALLOC_GEOMETRY_DESCRIPTOR_BYTES UINT32_C(8)
#define NALLOC_GEOMETRY_CHUNK_PAGE_SHIFT UINT32_C(9)
#define NALLOC_GEOMETRY_CHUNK_PAGES                                            \
  (UINT32_C(1) << NALLOC_GEOMETRY_CHUNK_PAGE_SHIFT)

typedef struct {
  uintptr_t user_base;
  uintptr_t metadata_base;
  uintptr_t window_bytes;
  unsigned int page_shift;
} nalloc_geometry_model;

static inline uintptr_t
nalloc_geometry_descriptor_unchecked(const nalloc_geometry_model *geometry,
                                     uintptr_t address) {
  const uintptr_t offset = address - geometry->user_base;
  const uintptr_t page_id = offset >> geometry->page_shift;
  return geometry->metadata_base +
         page_id * (uintptr_t)NALLOC_GEOMETRY_DESCRIPTOR_BYTES;
}

static inline bool
nalloc_geometry_descriptor_checked(const nalloc_geometry_model *geometry,
                                   uintptr_t address, uintptr_t *descriptor) {
  if (geometry->page_shift >= sizeof(uintptr_t) * 8U ||
      address < geometry->user_base) {
    return false;
  }
  const uintptr_t offset = address - geometry->user_base;
  if (offset >= geometry->window_bytes) {
    return false;
  }
  const uintptr_t page_id = offset >> geometry->page_shift;
  if (page_id > UINT32_MAX) {
    return false;
  }
  if (page_id > UINTPTR_MAX / NALLOC_GEOMETRY_DESCRIPTOR_BYTES) {
    return false;
  }
  const uintptr_t metadata_offset =
      page_id * (uintptr_t)NALLOC_GEOMETRY_DESCRIPTOR_BYTES;
  if (geometry->metadata_base > UINTPTR_MAX - metadata_offset) {
    return false;
  }
  *descriptor = geometry->metadata_base + metadata_offset;
  return true;
}

static inline bool
nalloc_geometry_page_address_checked(const nalloc_geometry_model *geometry,
                                     uint32_t page_id, uintptr_t *address) {
  if (geometry->page_shift >= sizeof(uintptr_t) * 8U) {
    return false;
  }
  const uintptr_t offset = (uintptr_t)page_id << geometry->page_shift;
  if ((offset >> geometry->page_shift) != (uintptr_t)page_id ||
      offset >= geometry->window_bytes ||
      geometry->user_base > UINTPTR_MAX - offset) {
    return false;
  }
  *address = geometry->user_base + offset;
  return true;
}

static inline uint32_t nalloc_geometry_chunk_id(uint32_t page_id) {
  return page_id >> NALLOC_GEOMETRY_CHUNK_PAGE_SHIFT;
}

static inline uint16_t nalloc_geometry_page_in_chunk(uint32_t page_id) {
  return (uint16_t)(page_id & (NALLOC_GEOMETRY_CHUNK_PAGES - 1U));
}

#endif
