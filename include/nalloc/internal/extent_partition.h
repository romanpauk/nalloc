#ifndef NALLOC_INTERNAL_EXTENT_PARTITION_H
#define NALLOC_INTERNAL_EXTENT_PARTITION_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/generated/extent_classes.h"
#include "nalloc/internal/generated/extent_partitions.h"
#include "nalloc/internal/geometry.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_extent_partition_chunk_kind;

#define NALLOC_EXTENT_PARTITION_CHUNK_INVALID UINT8_C(0)
#define NALLOC_EXTENT_PARTITION_CHUNK_ORDINARY UINT8_C(1)
#define NALLOC_EXTENT_PARTITION_CHUNK_EXTENT UINT8_C(2)
#define NALLOC_EXTENT_PARTITION_CHUNK_PADDING UINT8_C(3)

typedef struct {
  uint32_t chunk_count;
  uint32_t ordinary_chunk_count;
} nalloc_extent_partition_record;

typedef struct {
  uint32_t first_chunk;
  uint32_t extent_count;
} nalloc_extent_partition_class_span;

typedef struct {
  nalloc_extent_class_id extent_class;
  uint8_t reserved;
  nalloc_extent_group_id group;
  nalloc_extent_id extent;
  uint16_t chunk_offset;
} nalloc_extent_partition_route;

typedef struct {
  nalloc_chunk_id first_chunk;
  uint16_t extent_count;
  nalloc_extent_class_id extent_class;
  uint8_t reserved;
} nalloc_extent_partition_group_config;

extern const nalloc_extent_partition_record
    nalloc_extent_partition_records[NALLOC_EXTENT_PARTITION_PROFILE_COUNT];
extern const nalloc_extent_partition_class_span
    nalloc_extent_partition_class_spans[NALLOC_EXTENT_PARTITION_PROFILE_COUNT]
                                       [NALLOC_EXTENT_CLASS_COUNT];

#if defined(__cplusplus)
static_assert(sizeof(nalloc_extent_partition_record) ==
              NALLOC_EXTENT_PARTITION_RECORD_BYTES);
static_assert(sizeof(nalloc_extent_partition_class_span) ==
              NALLOC_EXTENT_PARTITION_CLASS_SPAN_BYTES);
static_assert(sizeof(nalloc_extent_partition_route) == 8U);
static_assert(sizeof(nalloc_extent_partition_group_config) == 8U);
#else
_Static_assert(sizeof(nalloc_extent_partition_record) ==
                   NALLOC_EXTENT_PARTITION_RECORD_BYTES,
               "extent-partition records must remain compact");
_Static_assert(sizeof(nalloc_extent_partition_class_span) ==
                   NALLOC_EXTENT_PARTITION_CLASS_SPAN_BYTES,
               "extent-partition extent_class spans must remain compact");
_Static_assert(sizeof(nalloc_extent_partition_route) == 8U,
               "extent-partition routes must remain compact");
_Static_assert(sizeof(nalloc_extent_partition_group_config) == 8U,
               "extent-partition group configs must remain compact");
#endif

static inline const nalloc_extent_partition_record *
nalloc_extent_partition_record_for(nalloc_geometry_profile profile) {
  return &nalloc_extent_partition_records[profile];
}

static inline bool nalloc_extent_partition_chunk_is_ordinary(
    const nalloc_extent_partition_record *partition, nalloc_chunk_id chunk) {
  return chunk.value < partition->ordinary_chunk_count;
}

NALLOC_NOINLINE NALLOC_COLD const nalloc_extent_partition_record *
nalloc_extent_partition_try_record(nalloc_geometry_profile profile);
NALLOC_NOINLINE NALLOC_COLD const nalloc_extent_partition_class_span *
nalloc_extent_partition_try_class_span(nalloc_geometry_profile profile,
                                       nalloc_extent_class_id extent_class);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_partition_is_canonical(
    nalloc_geometry_profile profile,
    const nalloc_extent_partition_record *partition,
    const nalloc_extent_partition_class_span *spans);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_partition_try_chunk_is_ordinary(nalloc_geometry_profile profile,
                                              nalloc_chunk_id chunk);
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_partition_chunk_kind
nalloc_extent_partition_try_classify(nalloc_geometry_profile profile,
                                     nalloc_chunk_id chunk,
                                     nalloc_extent_partition_route *route);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_partition_try_group_count(nalloc_geometry_profile profile,
                                        nalloc_extent_class_id extent_class,
                                        uint16_t *group_count);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_partition_try_group_config(
    nalloc_geometry_profile profile, nalloc_extent_class_id extent_class,
    nalloc_extent_group_id group, nalloc_extent_partition_group_config *config);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
