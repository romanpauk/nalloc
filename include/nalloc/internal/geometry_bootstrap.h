#ifndef NALLOC_INTERNAL_GEOMETRY_BOOTSTRAP_H
#define NALLOC_INTERNAL_GEOMETRY_BOOTSTRAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/chunk_lifecycle.h"
#include "nalloc/internal/geometry.h"
#include "nalloc/internal/metadata_commit.h"
#include "nalloc/internal/page_bitmap.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_geometry_region_kind;

#define NALLOC_GEOMETRY_REGION_PAYLOAD UINT8_C(0)
#define NALLOC_GEOMETRY_REGION_DESCRIPTOR UINT8_C(1)
#define NALLOC_GEOMETRY_REGION_LOCAL UINT8_C(2)
#define NALLOC_GEOMETRY_REGION_REMOTE UINT8_C(3)
#define NALLOC_GEOMETRY_REGION_PAGE_RANGE UINT8_C(4)
#define NALLOC_GEOMETRY_REGION_CHUNK UINT8_C(5)
#define NALLOC_GEOMETRY_REGION_LIFECYCLE UINT8_C(6)
#define NALLOC_GEOMETRY_REGION_MANIFEST UINT8_C(7)
#define NALLOC_GEOMETRY_REGION_REGISTRY UINT8_C(8)
#define NALLOC_GEOMETRY_REGION_COMMIT_STATE UINT8_C(9)
#define NALLOC_GEOMETRY_REGION_PAGE_RANGE_COMMIT_STATE UINT8_C(10)
#define NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE UINT8_C(11)
#define NALLOC_GEOMETRY_REGION_COMMIT_ROOT UINT8_C(12)
#define NALLOC_GEOMETRY_REGION_COUNT UINT8_C(13)

#define NALLOC_GEOMETRY_LOCAL_RECORD_BYTES ((size_t)UINT32_C(64))
#define NALLOC_GEOMETRY_REMOTE_RECORD_BYTES ((size_t)UINT32_C(64))
#define NALLOC_GEOMETRY_PAGE_RANGE_RECORD_BYTES ((size_t)UINT32_C(32))
#define NALLOC_GEOMETRY_MANIFEST_RECORD_BYTES NALLOC_CACHE_LINE_BYTES
#define NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT UINT16_C(4095)
#define NALLOC_GEOMETRY_REGISTRY_RECORD_BYTES NALLOC_CACHE_LINE_BYTES
#define NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT UINT16_C(4095)
#define NALLOC_GEOMETRY_CHUNK_RECORD_BYTES NALLOC_CHUNK_PAGE_BITMAP_BYTES
#define NALLOC_GEOMETRY_CHUNK_RECORD_GROUP UINT32_C(256)

typedef struct {
  nalloc_geometry geometry;
  nalloc_vm_region reservations[NALLOC_GEOMETRY_REGION_COUNT];
  uintptr_t bases[NALLOC_GEOMETRY_REGION_COUNT];
  size_t usable_bytes[NALLOC_GEOMETRY_REGION_COUNT];
  size_t page_size;
  size_t huge_page_size;
  uint32_t vm_capabilities;
  uint32_t ordinary_chunk_count;
} nalloc_geometry_layout;

#if UINTPTR_MAX == UINT64_MAX && SIZE_MAX == UINT64_MAX
#if defined(__cplusplus)
static_assert(sizeof(nalloc_geometry_layout) == 544U);
#else
_Static_assert(sizeof(nalloc_geometry_layout) == 544U,
               "64-bit geometry layout size is part of the footprint budget");
#endif
#endif

typedef struct {
  uintptr_t target_page;
  uintptr_t state_page;
  uintptr_t state_record;
  uintptr_t root_record;
} nalloc_geometry_commit_location;

typedef struct {
  uintptr_t record;
  uintptr_t target_page;
  uintptr_t state_page;
  uintptr_t state_record;
  uintptr_t root_page;
  uintptr_t root_record;
  uintptr_t top_record;
} nalloc_geometry_deep_commit_location;

typedef nalloc_geometry_deep_commit_location
    nalloc_geometry_page_range_commit_location;
typedef nalloc_geometry_deep_commit_location
    nalloc_geometry_slab_commit_location;

const char *
nalloc_geometry_region_name(nalloc_geometry_region_kind region_kind);
bool nalloc_geometry_layout_has_reservations(
    const nalloc_geometry_layout *layout);
bool nalloc_geometry_chunk_shard_stride(size_t page_size, size_t *stride);
bool nalloc_geometry_layout_try_chunk_record(
    const nalloc_geometry_layout *layout, nalloc_chunk_id chunk,
    uintptr_t *record);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_geometry_layout_try_lifecycle_record(
    const nalloc_geometry_layout *layout, nalloc_chunk_id chunk,
    uintptr_t *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_geometry_layout_try_manifest_record(const nalloc_geometry_layout *layout,
                                           uint16_t slot, uintptr_t *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_geometry_layout_try_registry_record(const nalloc_geometry_layout *layout,
                                           uint16_t slot, uintptr_t *record);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_geometry_layout_try_commit_location(
    const nalloc_geometry_layout *layout,
    nalloc_geometry_region_kind target_region, uintptr_t target_address,
    nalloc_geometry_commit_location *location);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_geometry_layout_try_page_range_record(
    const nalloc_geometry_layout *layout, nalloc_page_id page,
    uintptr_t *record);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_geometry_layout_try_slab_record(
    const nalloc_geometry_layout *layout,
    nalloc_geometry_region_kind record_region, nalloc_page_id page,
    uintptr_t *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_geometry_layout_try_page_range_commit_location(
    const nalloc_geometry_layout *layout, nalloc_page_id page,
    nalloc_geometry_page_range_commit_location *location);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_geometry_layout_try_slab_commit_location(
    const nalloc_geometry_layout *layout,
    nalloc_geometry_region_kind record_region, nalloc_page_id page,
    nalloc_geometry_slab_commit_location *location);

/*
 * Tries preferred_profile and each smaller profile in numeric order. Every
 * region has an inaccessible leading and trailing guard. Only the bounded
 * commit-root region is committed and initialized; all other usable pages
 * remain inaccessible. Layout must not already own reservations. Ordinary
 * failure leaves layout empty; an OS release failure may leave cleanup-only
 * reservation handles that layout_release must retry.
 */
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status nalloc_geometry_layout_bootstrap(
    const nalloc_vm_backend *backend, nalloc_geometry_profile preferred_profile,
    nalloc_geometry_layout *layout);
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status nalloc_geometry_layout_release(
    const nalloc_vm_backend *backend, nalloc_geometry_layout *layout);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
