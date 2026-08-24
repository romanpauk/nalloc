#ifndef NALLOC_TEST_SUPPORT_OWNED_CHUNK_MANIFESTS_H
#define NALLOC_TEST_SUPPORT_OWNED_CHUNK_MANIFESTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/owned_chunk_manifest.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_OWNED_CHUNK_MANIFEST_COUNT UINT8_C(4)

bool nalloc_test_owned_chunk_manifest_reset(uint8_t manifest_index);
nalloc_owned_chunk_manifest *
nalloc_test_owned_chunk_manifest(uint8_t manifest_index);
size_t nalloc_test_owned_chunk_manifest_size(void);
size_t nalloc_test_owned_chunk_manifest_alignment(void);

/* Quiescent corruption and exact-encoding hooks. */
bool nalloc_test_owned_chunk_manifest_force_entry(uint8_t manifest_index,
                                                  uint8_t entry_index,
                                                  uint64_t raw);
bool nalloc_test_owned_chunk_manifest_load_entry(uint8_t manifest_index,
                                                 uint8_t entry_index,
                                                 uint64_t *raw);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
