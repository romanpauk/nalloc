#ifndef NALLOC_INTERNAL_LARGE_PARTITION_H
#define NALLOC_INTERNAL_LARGE_PARTITION_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/generated/large_partitions.h"
#include "nalloc/internal/generated/large_zones.h"
#include "nalloc/internal/geometry.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_large_partition_chunk_kind;

#define NALLOC_LARGE_PARTITION_CHUNK_INVALID UINT8_C(0)
#define NALLOC_LARGE_PARTITION_CHUNK_ORDINARY UINT8_C(1)
#define NALLOC_LARGE_PARTITION_CHUNK_LARGE UINT8_C(2)
#define NALLOC_LARGE_PARTITION_CHUNK_PADDING UINT8_C(3)

typedef struct {
  uint32_t chunk_count;
  uint32_t ordinary_chunk_count;
} nalloc_large_partition_record;

typedef struct {
  uint32_t first_chunk;
  uint32_t extent_count;
} nalloc_large_partition_zone_span;

typedef struct {
  nalloc_large_zone_id zone;
  uint8_t reserved;
  nalloc_large_group_id group;
  nalloc_extent_id extent;
  uint16_t chunk_offset;
} nalloc_large_partition_route;

typedef struct {
  nalloc_chunk_id first_chunk;
  uint16_t extent_count;
  nalloc_large_zone_id zone;
  uint8_t reserved;
} nalloc_large_partition_group_config;

extern const nalloc_large_partition_record
    nalloc_large_partition_records[NALLOC_LARGE_PARTITION_PROFILE_COUNT];
extern const nalloc_large_partition_zone_span
    nalloc_large_partition_zone_spans[NALLOC_LARGE_PARTITION_PROFILE_COUNT]
                                     [NALLOC_LARGE_ZONE_COUNT];

#if defined(__cplusplus)
static_assert(sizeof(nalloc_large_partition_record) ==
              NALLOC_LARGE_PARTITION_RECORD_BYTES);
static_assert(sizeof(nalloc_large_partition_zone_span) ==
              NALLOC_LARGE_PARTITION_ZONE_SPAN_BYTES);
static_assert(sizeof(nalloc_large_partition_route) == 8U);
static_assert(sizeof(nalloc_large_partition_group_config) == 8U);
#else
_Static_assert(sizeof(nalloc_large_partition_record) ==
                   NALLOC_LARGE_PARTITION_RECORD_BYTES,
               "large-partition records must remain compact");
_Static_assert(sizeof(nalloc_large_partition_zone_span) ==
                   NALLOC_LARGE_PARTITION_ZONE_SPAN_BYTES,
               "large-partition zone spans must remain compact");
_Static_assert(sizeof(nalloc_large_partition_route) == 8U,
               "large-partition routes must remain compact");
_Static_assert(sizeof(nalloc_large_partition_group_config) == 8U,
               "large-partition group configs must remain compact");
#endif

static inline const nalloc_large_partition_record *
nalloc_large_partition_record_for(nalloc_geometry_profile profile) {
  return &nalloc_large_partition_records[profile];
}

static inline bool nalloc_large_partition_chunk_is_ordinary_unchecked(
    const nalloc_large_partition_record *partition, nalloc_chunk_id chunk) {
  return chunk.value < partition->ordinary_chunk_count;
}

NALLOC_NOINLINE NALLOC_COLD const nalloc_large_partition_record *
nalloc_large_partition_record_checked(nalloc_geometry_profile profile);
NALLOC_NOINLINE NALLOC_COLD const nalloc_large_partition_zone_span *
nalloc_large_partition_zone_span_checked(nalloc_geometry_profile profile,
                                         nalloc_large_zone_id zone);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_large_partition_is_canonical(
    nalloc_geometry_profile profile,
    const nalloc_large_partition_record *partition,
    const nalloc_large_partition_zone_span *spans);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_partition_chunk_is_ordinary_checked(
    nalloc_geometry_profile profile, nalloc_chunk_id chunk);
NALLOC_NOINLINE NALLOC_COLD nalloc_large_partition_chunk_kind
nalloc_large_partition_classify_checked(nalloc_geometry_profile profile,
                                        nalloc_chunk_id chunk,
                                        nalloc_large_partition_route *route);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_partition_group_count_checked(nalloc_geometry_profile profile,
                                           nalloc_large_zone_id zone,
                                           uint16_t *group_count);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_large_partition_group_config_checked(
    nalloc_geometry_profile profile, nalloc_large_zone_id zone,
    nalloc_large_group_id group, nalloc_large_partition_group_config *config);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
