#ifndef NALLOC_INTERNAL_OWNED_CHUNK_MANIFEST_H
#define NALLOC_INTERNAL_OWNED_CHUNK_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/page_arena.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_OWNED_CHUNK_MANIFEST_CAPACITY NALLOC_PAGE_ARENA_CHUNK_CAPACITY
#define NALLOC_OWNED_CHUNK_MANIFEST_BYTES NALLOC_CACHE_LINE_BYTES

#if defined(__cplusplus)
typedef struct nalloc_owned_chunk_manifest nalloc_owned_chunk_manifest;
#else
typedef struct nalloc_owned_chunk_manifest {
  NALLOC_ALIGNAS(64) uint64_t entries[NALLOC_OWNED_CHUNK_MANIFEST_CAPACITY];
} nalloc_owned_chunk_manifest;

_Static_assert(sizeof(nalloc_owned_chunk_manifest) ==
                   NALLOC_OWNED_CHUNK_MANIFEST_BYTES,
               "owned-chunk manifest must remain one cache line");
_Static_assert(_Alignof(nalloc_owned_chunk_manifest) == NALLOC_CACHE_LINE_BYTES,
               "owned-chunk manifests must not share cache lines");
#endif

/* The owner initializes or republishes this ordinary immutable record before
 * release-publishing registry ABANDONED. The sole acquire adopter may restore
 * it while registry state is ADOPTING. No concurrent unsynchronized access is
 * permitted. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_owned_chunk_manifest_initialize(nalloc_owned_chunk_manifest *manifest);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_owned_chunk_manifest_publish(nalloc_owned_chunk_manifest *manifest,
                                    const nalloc_page_arena *arena,
                                    const nalloc_geometry_layout *layout);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_owned_chunk_manifest_restore(
    const nalloc_owned_chunk_manifest *manifest, nalloc_owner_token owner,
    const nalloc_geometry_layout *layout, nalloc_page_arena *arena);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_owned_chunk_manifest_count(const nalloc_owned_chunk_manifest *manifest,
                                  const nalloc_geometry_layout *layout,
                                  uint8_t *chunk_count);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_owned_chunk_manifest_is_canonical(
    const nalloc_owned_chunk_manifest *manifest,
    const nalloc_geometry_layout *layout);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
