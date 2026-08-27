#include "nalloc/internal/owned_chunk_manifest.h"

#define NALLOC_OWNED_CHUNK_MANIFEST_CHUNK_BITS UINT32_C(23)
#define NALLOC_OWNED_CHUNK_MANIFEST_GENERATION_SHIFT                           \
  NALLOC_OWNED_CHUNK_MANIFEST_CHUNK_BITS
#define NALLOC_OWNED_CHUNK_MANIFEST_DESCRIBED_SHIFT UINT32_C(52)
#define NALLOC_OWNED_CHUNK_MANIFEST_ISOLATED_SHIFT UINT32_C(53)
#define NALLOC_OWNED_CHUNK_MANIFEST_CHUNK_MASK UINT64_C(0x7fffff)
#define NALLOC_OWNED_CHUNK_MANIFEST_GENERATION_MASK                            \
  (UINT64_C(0x1fffffff) << NALLOC_OWNED_CHUNK_MANIFEST_GENERATION_SHIFT)
#define NALLOC_OWNED_CHUNK_MANIFEST_DESCRIBED_MASK                             \
  (UINT64_C(1) << NALLOC_OWNED_CHUNK_MANIFEST_DESCRIBED_SHIFT)
#define NALLOC_OWNED_CHUNK_MANIFEST_ISOLATED_MASK                              \
  (UINT64_C(1) << NALLOC_OWNED_CHUNK_MANIFEST_ISOLATED_SHIFT)
#define NALLOC_OWNED_CHUNK_MANIFEST_RESERVED_MASK UINT64_C(0xffc0000000000000)

static uint64_t nalloc_owned_chunk_manifest_pack(nalloc_page_arena_entry entry,
                                                 bool described,
                                                 bool isolated) {
  return (uint64_t)entry.chunk.value |
         ((uint64_t)entry.generation
          << NALLOC_OWNED_CHUNK_MANIFEST_GENERATION_SHIFT) |
         (described ? NALLOC_OWNED_CHUNK_MANIFEST_DESCRIBED_MASK
                    : UINT64_C(0)) |
         (isolated ? NALLOC_OWNED_CHUNK_MANIFEST_ISOLATED_MASK : UINT64_C(0));
}

static nalloc_page_arena_entry
nalloc_owned_chunk_manifest_unpack(uint64_t raw) {
  const nalloc_page_arena_entry entry = {
      .chunk = nalloc_chunk_id_make(
          (uint32_t)(raw & NALLOC_OWNED_CHUNK_MANIFEST_CHUNK_MASK)),
      .generation =
          (uint32_t)((raw & NALLOC_OWNED_CHUNK_MANIFEST_GENERATION_MASK) >>
                     NALLOC_OWNED_CHUNK_MANIFEST_GENERATION_SHIFT),
  };
  return entry;
}

static bool nalloc_owned_chunk_manifest_entry_is_described(uint64_t raw) {
  return (raw & NALLOC_OWNED_CHUNK_MANIFEST_DESCRIBED_MASK) != 0U;
}

static bool nalloc_owned_chunk_manifest_entry_is_isolated(uint64_t raw) {
  return (raw & NALLOC_OWNED_CHUNK_MANIFEST_ISOLATED_MASK) != 0U;
}

bool nalloc_owned_chunk_manifest_initialize(
    nalloc_owned_chunk_manifest *manifest) {
  if (manifest == NULL) {
    return false;
  }
  *manifest = (nalloc_owned_chunk_manifest){0};
  return true;
}

bool nalloc_owned_chunk_manifest_is_canonical(
    const nalloc_owned_chunk_manifest *manifest,
    const nalloc_geometry_layout *layout) {
  if (manifest == NULL || layout == NULL ||
      layout->geometry.chunk_count == 0U || layout->geometry.page_count == 0U ||
      layout->page_size == 0U ||
      layout->geometry.chunk_count >
          (UINT32_C(1) << NALLOC_OWNED_CHUNK_MANIFEST_CHUNK_BITS)) {
    return false;
  }
  bool found_unused = false;
  for (uint8_t index = 0U; index < NALLOC_OWNED_CHUNK_MANIFEST_CAPACITY;
       ++index) {
    const uint64_t raw = manifest->entries[index];
    if (raw == 0U) {
      found_unused = true;
      continue;
    }
    if (found_unused ||
        (raw & NALLOC_OWNED_CHUNK_MANIFEST_RESERVED_MASK) != 0U) {
      return false;
    }
    const nalloc_page_arena_entry entry =
        nalloc_owned_chunk_manifest_unpack(raw);
    if (entry.chunk.value >= layout->geometry.chunk_count ||
        entry.generation == 0U ||
        entry.generation > NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX) {
      return false;
    }
    for (uint8_t prior = 0U; prior < index; ++prior) {
      if (nalloc_owned_chunk_manifest_unpack(manifest->entries[prior])
              .chunk.value == entry.chunk.value) {
        return false;
      }
    }
  }
  return true;
}

bool nalloc_owned_chunk_manifest_count(
    const nalloc_owned_chunk_manifest *manifest,
    const nalloc_geometry_layout *layout, uint8_t *chunk_count) {
  if (chunk_count == NULL ||
      !nalloc_owned_chunk_manifest_is_canonical(manifest, layout)) {
    return false;
  }
  uint8_t count = 0U;
  while (count < NALLOC_OWNED_CHUNK_MANIFEST_CAPACITY &&
         manifest->entries[count] != 0U) {
    ++count;
  }
  *chunk_count = count;
  return true;
}

bool nalloc_owned_chunk_manifest_publish(nalloc_owned_chunk_manifest *manifest,
                                         const nalloc_page_arena *arena,
                                         const nalloc_geometry_layout *layout) {
  if (manifest == NULL ||
      !nalloc_page_arena_structure_is_canonical(arena, layout)) {
    return false;
  }
  nalloc_owned_chunk_manifest next = {0};
  for (uint8_t index = 0U; index < arena->chunk_count; ++index) {
    next.entries[index] = nalloc_owned_chunk_manifest_pack(
        arena->entries[index],
        (arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << index)) != 0U,
        (arena->isolated_chunk_mask & (uint8_t)(UINT8_C(1) << index)) != 0U);
  }
  *manifest = next;
  return true;
}

bool nalloc_owned_chunk_manifest_restore(
    const nalloc_owned_chunk_manifest *manifest, nalloc_owner_token owner,
    const nalloc_geometry_layout *layout, nalloc_page_arena *arena) {
  if (arena == NULL || !nalloc_owner_token_is_valid(owner) ||
      !nalloc_owned_chunk_manifest_is_canonical(manifest, layout)) {
    return false;
  }
  nalloc_page_arena restored;
  if (!nalloc_page_arena_initialize(&restored, owner)) {
    return false;
  }
  while (restored.chunk_count < NALLOC_OWNED_CHUNK_MANIFEST_CAPACITY) {
    const uint8_t index = restored.chunk_count;
    const uint64_t raw = manifest->entries[index];
    if (raw == 0U) {
      break;
    }
    restored.entries[index] = nalloc_owned_chunk_manifest_unpack(raw);
    if (nalloc_owned_chunk_manifest_entry_is_described(raw)) {
      restored.described_chunk_mask |= (uint8_t)(UINT8_C(1) << index);
    }
    if (nalloc_owned_chunk_manifest_entry_is_isolated(raw)) {
      restored.isolated_chunk_mask |= (uint8_t)(UINT8_C(1) << index);
    }
    ++restored.chunk_count;
  }
  *arena = restored;
  return true;
}
