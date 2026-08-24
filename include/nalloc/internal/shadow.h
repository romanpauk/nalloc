#ifndef NALLOC_INTERNAL_SHADOW_H
#define NALLOC_INTERNAL_SHADOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uintptr_t payload_base;
  uintptr_t payload_bytes;
  uintptr_t shadow_base;
  uintptr_t shadow_bytes;
  uintptr_t entry_count;
  size_t entry_bytes;
  unsigned int granule_shift;
} nalloc_shadow_mapper;

typedef struct {
  uintptr_t payload_base;
  size_t payload_bytes;
  uintptr_t shadow_base;
  size_t entry_bytes;
  unsigned int granule_shift;
} nalloc_shadow_config;

bool nalloc_shadow_configure(nalloc_shadow_config config,
                             nalloc_shadow_mapper *mapper);

static inline uintptr_t
nalloc_shadow_for_address_unchecked(const nalloc_shadow_mapper *mapper,
                                    uintptr_t address) {
  const uintptr_t index =
      (address - mapper->payload_base) >> mapper->granule_shift;
  return mapper->shadow_base + index * (uintptr_t)mapper->entry_bytes;
}

static inline bool
nalloc_shadow_for_address_checked(const nalloc_shadow_mapper *mapper,
                                  uintptr_t address, uintptr_t *shadow) {
  if (mapper == NULL || shadow == NULL || address < mapper->payload_base) {
    return false;
  }
  const uintptr_t offset = address - mapper->payload_base;
  if (offset >= mapper->payload_bytes) {
    return false;
  }
  *shadow = nalloc_shadow_for_address_unchecked(mapper, address);
  return true;
}

static inline bool
nalloc_shadow_for_index_checked(const nalloc_shadow_mapper *mapper,
                                uintptr_t index, uintptr_t *shadow) {
  if (mapper == NULL || shadow == NULL || index >= mapper->entry_count) {
    return false;
  }
  *shadow = mapper->shadow_base + index * (uintptr_t)mapper->entry_bytes;
  return true;
}

static inline bool
nalloc_shadow_index_for_address_checked(const nalloc_shadow_mapper *mapper,
                                        uintptr_t address, uintptr_t *index) {
  if (mapper == NULL || index == NULL || address < mapper->payload_base) {
    return false;
  }
  const uintptr_t offset = address - mapper->payload_base;
  if (offset >= mapper->payload_bytes) {
    return false;
  }
  *index = offset >> mapper->granule_shift;
  return true;
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif
