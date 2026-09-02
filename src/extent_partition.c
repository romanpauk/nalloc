#include "nalloc/internal/extent_partition.h"

#include "nalloc/internal/extent_class.h"

const nalloc_extent_partition_record
    nalloc_extent_partition_records[NALLOC_EXTENT_PARTITION_PROFILE_COUNT] = {
#include "nalloc/internal/generated/extent_partition_data.inc"
};

const nalloc_extent_partition_class_span
    nalloc_extent_partition_class_spans[NALLOC_EXTENT_PARTITION_PROFILE_COUNT]
                                       [NALLOC_EXTENT_CLASS_COUNT] = {
#include "nalloc/internal/generated/extent_partition_class_data.inc"
};

_Static_assert(sizeof(nalloc_extent_partition_records) == 24U,
               "partition records have a fixed 24-byte footprint");
_Static_assert(sizeof(nalloc_extent_partition_class_spans) == 600U,
               "partition spans have a fixed 600-byte footprint");
_Static_assert(NALLOC_EXTENT_PARTITION_PROFILE_COUNT ==
                   NALLOC_GEOMETRY_PROFILE_COUNT,
               "partition records must cover every geometry profile");

static nalloc_extent_partition_route
nalloc_extent_partition_invalid_route(void) {
  return (nalloc_extent_partition_route){
      .extent_class = nalloc_extent_class_id_invalid(),
      .reserved = 0U,
      .group = nalloc_extent_group_id_invalid(),
      .extent = nalloc_extent_id_invalid(),
      .chunk_offset = 0U,
  };
}

const nalloc_extent_partition_record *
nalloc_extent_partition_try_record(nalloc_geometry_profile profile) {
  return profile < NALLOC_EXTENT_PARTITION_PROFILE_COUNT
             ? nalloc_extent_partition_record_for(profile)
             : NULL;
}

const nalloc_extent_partition_class_span *
nalloc_extent_partition_try_class_span(nalloc_geometry_profile profile,
                                       nalloc_extent_class_id extent_class) {
  if (profile >= NALLOC_EXTENT_PARTITION_PROFILE_COUNT ||
      !nalloc_extent_class_id_is_valid(extent_class) ||
      extent_class.value >= NALLOC_EXTENT_CLASS_COUNT) {
    return NULL;
  }
  return &nalloc_extent_partition_class_spans[profile][extent_class.value];
}

bool nalloc_extent_partition_is_canonical(
    nalloc_geometry_profile profile,
    const nalloc_extent_partition_record *partition,
    const nalloc_extent_partition_class_span *spans) {
  if (profile >= NALLOC_EXTENT_PARTITION_PROFILE_COUNT || partition == NULL ||
      spans == NULL) {
    return false;
  }
  const nalloc_extent_partition_record *const expected_partition =
      nalloc_extent_partition_record_for(profile);
  if (partition->chunk_count != expected_partition->chunk_count ||
      partition->ordinary_chunk_count !=
          expected_partition->ordinary_chunk_count ||
      partition->chunk_count == 0U ||
      partition->ordinary_chunk_count >= partition->chunk_count ||
      partition->ordinary_chunk_count % UINT32_C(256) != 0U ||
      partition->chunk_count - partition->ordinary_chunk_count !=
          partition->chunk_count / NALLOC_EXTENT_PARTITION_RESERVE_DIVISOR) {
    return false;
  }

  uint64_t previous_end = partition->ordinary_chunk_count;
  for (uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
    const nalloc_extent_class_id extent_class =
        nalloc_extent_class_id_make(index);
    const nalloc_extent_class_record *const class_record =
        nalloc_extent_class_try_record(extent_class);
    const nalloc_extent_partition_class_span *const expected_span =
        &nalloc_extent_partition_class_spans[profile][index];
    const nalloc_extent_partition_class_span *const span = &spans[index];
    if (class_record == NULL ||
        !nalloc_extent_class_record_is_canonical(extent_class, class_record) ||
        span->first_chunk != expected_span->first_chunk ||
        span->extent_count != expected_span->extent_count ||
        span->extent_count == 0U || span->first_chunk < previous_end ||
        span->first_chunk % class_record->stride_chunks != 0U) {
      return false;
    }
    const uint64_t end =
        (uint64_t)span->first_chunk +
        (uint64_t)span->extent_count * (uint64_t)class_record->stride_chunks;
    const uint64_t group_count =
        ((uint64_t)span->extent_count +
         (uint64_t)NALLOC_EXTENT_CLASS_GROUP_CAPACITY - UINT64_C(1)) /
        (uint64_t)NALLOC_EXTENT_CLASS_GROUP_CAPACITY;
    if (end > partition->chunk_count || group_count > UINT16_MAX) {
      return false;
    }
    previous_end = end;
  }
  return true;
}

bool nalloc_extent_partition_try_chunk_is_ordinary(
    nalloc_geometry_profile profile, nalloc_chunk_id chunk) {
  const nalloc_extent_partition_record *const partition =
      nalloc_extent_partition_try_record(profile);
  return partition != NULL && nalloc_chunk_id_is_valid(chunk) &&
         chunk.value < partition->chunk_count &&
         nalloc_extent_partition_chunk_is_ordinary(partition, chunk);
}

nalloc_extent_partition_chunk_kind
nalloc_extent_partition_try_classify(nalloc_geometry_profile profile,
                                     nalloc_chunk_id chunk,
                                     nalloc_extent_partition_route *route) {
  if (route == NULL) {
    return NALLOC_EXTENT_PARTITION_CHUNK_INVALID;
  }
  *route = nalloc_extent_partition_invalid_route();
  const nalloc_extent_partition_record *const partition =
      nalloc_extent_partition_try_record(profile);
  if (partition == NULL || !nalloc_chunk_id_is_valid(chunk) ||
      chunk.value >= partition->chunk_count) {
    return NALLOC_EXTENT_PARTITION_CHUNK_INVALID;
  }
  if (chunk.value < partition->ordinary_chunk_count) {
    return NALLOC_EXTENT_PARTITION_CHUNK_ORDINARY;
  }

  uint8_t first = 0U;
  uint8_t count = NALLOC_EXTENT_CLASS_COUNT;
  while (count != 0U) {
    const uint8_t step = (uint8_t)(count / UINT8_C(2));
    const uint8_t probe = (uint8_t)(first + step);
    if (nalloc_extent_partition_class_spans[profile][probe].first_chunk <=
        chunk.value) {
      first = (uint8_t)(probe + UINT8_C(1));
      count = (uint8_t)(count - step - UINT8_C(1));
    } else {
      count = step;
    }
  }
  if (first == 0U) {
    return NALLOC_EXTENT_PARTITION_CHUNK_PADDING;
  }
  const uint8_t index = (uint8_t)(first - UINT8_C(1));
  const nalloc_extent_partition_class_span *const span =
      &nalloc_extent_partition_class_spans[profile][index];
  const nalloc_extent_class_record *const class_record =
      nalloc_extent_class_record_for(nalloc_extent_class_id_make(index));
  const uint32_t offset = chunk.value - span->first_chunk;
  const uint32_t ordinal = offset / class_record->stride_chunks;
  if (ordinal >= span->extent_count) {
    return NALLOC_EXTENT_PARTITION_CHUNK_PADDING;
  }
  route->extent_class = nalloc_extent_class_id_make(index);
  route->group = nalloc_extent_group_id_make(
      (uint16_t)(ordinal / NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
  route->extent = nalloc_extent_id_make(
      (uint16_t)(ordinal % NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
  route->chunk_offset = (uint16_t)(offset % class_record->stride_chunks);
  return NALLOC_EXTENT_PARTITION_CHUNK_EXTENT;
}

bool nalloc_extent_partition_try_group_count(
    nalloc_geometry_profile profile, nalloc_extent_class_id extent_class,
    uint16_t *group_count) {
  const nalloc_extent_partition_class_span *const span =
      nalloc_extent_partition_try_class_span(profile, extent_class);
  if (span == NULL || group_count == NULL) {
    return false;
  }
  const uint32_t count =
      (span->extent_count + NALLOC_EXTENT_CLASS_GROUP_CAPACITY - UINT32_C(1)) /
      NALLOC_EXTENT_CLASS_GROUP_CAPACITY;
  if (count > UINT16_MAX) {
    return false;
  }
  *group_count = (uint16_t)count;
  return true;
}

bool nalloc_extent_partition_try_group_config(
    nalloc_geometry_profile profile, nalloc_extent_class_id extent_class,
    nalloc_extent_group_id group,
    nalloc_extent_partition_group_config *config) {
  const nalloc_extent_partition_class_span *const span =
      nalloc_extent_partition_try_class_span(profile, extent_class);
  const nalloc_extent_class_record *const class_record =
      nalloc_extent_class_try_record(extent_class);
  uint16_t group_count = 0U;
  if (span == NULL || class_record == NULL || config == NULL ||
      !nalloc_extent_group_id_is_valid(group) ||
      !nalloc_extent_partition_try_group_count(profile, extent_class,
                                               &group_count) ||
      group.value >= group_count) {
    return false;
  }
  const uint32_t first_extent =
      (uint32_t)group.value * NALLOC_EXTENT_CLASS_GROUP_CAPACITY;
  const uint32_t remaining = span->extent_count - first_extent;
  const uint16_t extent_count =
      (uint16_t)(remaining < NALLOC_EXTENT_CLASS_GROUP_CAPACITY
                     ? remaining
                     : NALLOC_EXTENT_CLASS_GROUP_CAPACITY);
  const uint64_t first_chunk =
      (uint64_t)span->first_chunk +
      (uint64_t)first_extent * (uint64_t)class_record->stride_chunks;
  if (first_chunk >= NALLOC_CHUNK_ID_INVALID_VALUE) {
    return false;
  }
  *config = (nalloc_extent_partition_group_config){
      .first_chunk = nalloc_chunk_id_make((uint32_t)first_chunk),
      .extent_count = extent_count,
      .extent_class = extent_class,
      .reserved = 0U,
  };
  return true;
}
