#include "test-support/owned_chunk_manifests.h"

static NALLOC_ALIGNAS(64) nalloc_owned_chunk_manifest
    manifests[NALLOC_TEST_OWNED_CHUNK_MANIFEST_COUNT];

bool nalloc_test_owned_chunk_manifest_reset(uint8_t manifest_index) {
  return manifest_index < NALLOC_TEST_OWNED_CHUNK_MANIFEST_COUNT &&
         nalloc_owned_chunk_manifest_initialize(&manifests[manifest_index]);
}

nalloc_owned_chunk_manifest *
nalloc_test_owned_chunk_manifest(uint8_t manifest_index) {
  return manifest_index < NALLOC_TEST_OWNED_CHUNK_MANIFEST_COUNT
             ? &manifests[manifest_index]
             : NULL;
}

size_t nalloc_test_owned_chunk_manifest_size(void) {
  return sizeof(nalloc_owned_chunk_manifest);
}

size_t nalloc_test_owned_chunk_manifest_alignment(void) {
  return _Alignof(nalloc_owned_chunk_manifest);
}

// Fixture coordinates deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_owned_chunk_manifest_force_entry(uint8_t manifest_index,
                                                  uint8_t entry_index,
                                                  uint64_t raw) {
  nalloc_owned_chunk_manifest *const manifest =
      nalloc_test_owned_chunk_manifest(manifest_index);
  if (manifest == NULL || entry_index >= NALLOC_OWNED_CHUNK_MANIFEST_CAPACITY) {
    return false;
  }
  manifest->entries[entry_index] = raw;
  return true;
}

// Fixture coordinates deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_owned_chunk_manifest_load_entry(uint8_t manifest_index,
                                                 uint8_t entry_index,
                                                 uint64_t *raw) {
  nalloc_owned_chunk_manifest *const manifest =
      nalloc_test_owned_chunk_manifest(manifest_index);
  if (manifest == NULL || raw == NULL ||
      entry_index >= NALLOC_OWNED_CHUNK_MANIFEST_CAPACITY) {
    return false;
  }
  *raw = manifest->entries[entry_index];
  return true;
}
