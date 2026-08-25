#include "nalloc/internal/geometry_bootstrap.h"

#include "nalloc/internal/large_partition.h"

_Static_assert(NALLOC_GEOMETRY_LOCAL_RECORD_BYTES ==
                   NALLOC_GEOMETRY_REMOTE_RECORD_BYTES,
               "slab control planes share one arithmetic stride");

static bool
nalloc_geometry_region_kind_is_valid(nalloc_geometry_region_kind region_kind) {
  return region_kind < NALLOC_GEOMETRY_REGION_COUNT;
}

const char *
nalloc_geometry_region_name(nalloc_geometry_region_kind region_kind) {
  switch (region_kind) {
  case NALLOC_GEOMETRY_REGION_PAYLOAD:
    return "payload";
  case NALLOC_GEOMETRY_REGION_DESCRIPTOR:
    return "descriptor";
  case NALLOC_GEOMETRY_REGION_LOCAL:
    return "local";
  case NALLOC_GEOMETRY_REGION_REMOTE:
    return "remote";
  case NALLOC_GEOMETRY_REGION_RUN:
    return "run";
  case NALLOC_GEOMETRY_REGION_CHUNK:
    return "chunk";
  case NALLOC_GEOMETRY_REGION_LIFECYCLE:
    return "lifecycle";
  case NALLOC_GEOMETRY_REGION_MANIFEST:
    return "manifest";
  case NALLOC_GEOMETRY_REGION_REGISTRY:
    return "registry";
  case NALLOC_GEOMETRY_REGION_COMMIT_STATE:
    return "commit-state";
  case NALLOC_GEOMETRY_REGION_COMMIT_ROOT:
    return "commit-root";
  case NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE:
    return "run-commit-state";
  case NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE:
    return "slab-commit-state";
  default:
    return "invalid";
  }
}

bool nalloc_geometry_layout_has_reservations(
    const nalloc_geometry_layout *layout) {
  if (layout == NULL) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_GEOMETRY_REGION_COUNT; ++index) {
    if (layout->reservations[index].base != 0U) {
      return true;
    }
  }
  return false;
}

bool nalloc_geometry_chunk_shard_stride(size_t page_size, size_t *stride) {
  size_t record_bytes = 0U;
  return nalloc_size_multiply_checked(NALLOC_GEOMETRY_CHUNK_RECORD_GROUP,
                                      NALLOC_GEOMETRY_CHUNK_RECORD_BYTES,
                                      &record_bytes) &&
         nalloc_size_align_up_checked(record_bytes, page_size, stride);
}

bool nalloc_geometry_layout_chunk_record_checked(
    const nalloc_geometry_layout *layout, nalloc_chunk_id chunk,
    uintptr_t *record) {
  if (layout == NULL || record == NULL || !nalloc_chunk_id_is_valid(chunk) ||
      chunk.value >= layout->geometry.chunk_count || layout->page_size == 0U) {
    return false;
  }
  size_t shard_stride = 0U;
  size_t shard_offset = 0U;
  size_t local_offset = 0U;
  size_t offset = 0U;
  const size_t shard =
      (size_t)(chunk.value / NALLOC_GEOMETRY_CHUNK_RECORD_GROUP);
  const size_t local =
      (size_t)(chunk.value % NALLOC_GEOMETRY_CHUNK_RECORD_GROUP);
  if (layout->usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] <
          NALLOC_GEOMETRY_CHUNK_RECORD_BYTES ||
      !nalloc_geometry_chunk_shard_stride(layout->page_size, &shard_stride) ||
      !nalloc_size_multiply_checked(shard, shard_stride, &shard_offset) ||
      !nalloc_size_multiply_checked(local, NALLOC_GEOMETRY_CHUNK_RECORD_BYTES,
                                    &local_offset) ||
      !nalloc_size_add_checked(shard_offset, local_offset, &offset) ||
      offset > layout->usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] -
                   NALLOC_GEOMETRY_CHUNK_RECORD_BYTES ||
      offset > UINTPTR_MAX ||
      !nalloc_uintptr_add_checked(layout->bases[NALLOC_GEOMETRY_REGION_CHUNK],
                                  (uintptr_t)offset, record)) {
    return false;
  }
  return true;
}

bool nalloc_geometry_layout_lifecycle_record_checked(
    const nalloc_geometry_layout *layout, nalloc_chunk_id chunk,
    uintptr_t *record) {
  if (layout == NULL || record == NULL || !nalloc_chunk_id_is_valid(chunk) ||
      chunk.value >= layout->geometry.chunk_count ||
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] <
          NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES) {
    return false;
  }
  size_t offset = 0U;
  return nalloc_size_multiply_checked((size_t)chunk.value,
                                      NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES,
                                      &offset) &&
         offset <= layout->usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] -
                       NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES &&
         offset <= UINTPTR_MAX &&
         nalloc_uintptr_add_checked(
             layout->bases[NALLOC_GEOMETRY_REGION_LIFECYCLE], (uintptr_t)offset,
             record);
}

bool nalloc_geometry_layout_manifest_record_checked(
    const nalloc_geometry_layout *layout, uint16_t slot, uintptr_t *record) {
  if (layout == NULL || record == NULL ||
      slot >= NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT ||
      layout->bases[NALLOC_GEOMETRY_REGION_MANIFEST] == 0U ||
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST] <
          NALLOC_GEOMETRY_MANIFEST_RECORD_BYTES) {
    return false;
  }
  size_t offset = 0U;
  return nalloc_size_multiply_checked(
             (size_t)slot, NALLOC_GEOMETRY_MANIFEST_RECORD_BYTES, &offset) &&
         offset <= layout->usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST] -
                       NALLOC_GEOMETRY_MANIFEST_RECORD_BYTES &&
         offset <= UINTPTR_MAX &&
         nalloc_uintptr_add_checked(
             layout->bases[NALLOC_GEOMETRY_REGION_MANIFEST], (uintptr_t)offset,
             record);
}

bool nalloc_geometry_layout_registry_record_checked(
    const nalloc_geometry_layout *layout, uint16_t slot, uintptr_t *record) {
  if (layout == NULL || record == NULL ||
      slot >= NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT ||
      layout->bases[NALLOC_GEOMETRY_REGION_REGISTRY] == 0U ||
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY] <
          NALLOC_GEOMETRY_REGISTRY_RECORD_BYTES) {
    return false;
  }
  size_t offset = 0U;
  return nalloc_size_multiply_checked(
             (size_t)slot, NALLOC_GEOMETRY_REGISTRY_RECORD_BYTES, &offset) &&
         offset <= layout->usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY] -
                       NALLOC_GEOMETRY_REGISTRY_RECORD_BYTES &&
         offset <= UINTPTR_MAX &&
         nalloc_uintptr_add_checked(
             layout->bases[NALLOC_GEOMETRY_REGION_REGISTRY], (uintptr_t)offset,
             record);
}

bool nalloc_geometry_layout_run_record_checked(
    const nalloc_geometry_layout *layout, nalloc_page_id page,
    uintptr_t *record) {
  if (layout == NULL || record == NULL || !nalloc_page_id_is_valid(page) ||
      page.value >= layout->geometry.page_count ||
      layout->bases[NALLOC_GEOMETRY_REGION_RUN] == 0U ||
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_RUN] <
          NALLOC_GEOMETRY_RUN_RECORD_BYTES) {
    return false;
  }
  size_t offset = 0U;
  return nalloc_size_multiply_checked(
             (size_t)page.value, NALLOC_GEOMETRY_RUN_RECORD_BYTES, &offset) &&
         offset <= layout->usable_bytes[NALLOC_GEOMETRY_REGION_RUN] -
                       NALLOC_GEOMETRY_RUN_RECORD_BYTES &&
         offset <= UINTPTR_MAX &&
         nalloc_uintptr_add_checked(layout->bases[NALLOC_GEOMETRY_REGION_RUN],
                                    (uintptr_t)offset, record);
}

bool nalloc_geometry_layout_slab_record_checked(
    const nalloc_geometry_layout *layout,
    nalloc_geometry_region_kind record_region, nalloc_page_id page,
    uintptr_t *record) {
  const size_t record_bytes = NALLOC_GEOMETRY_LOCAL_RECORD_BYTES;
  if (layout == NULL || record == NULL ||
      (record_region != NALLOC_GEOMETRY_REGION_LOCAL &&
       record_region != NALLOC_GEOMETRY_REGION_REMOTE) ||
      !nalloc_page_id_is_valid(page) ||
      page.value >= layout->geometry.page_count ||
      layout->bases[record_region] == 0U ||
      layout->usable_bytes[record_region] < record_bytes) {
    return false;
  }
  size_t offset = 0U;
  return nalloc_size_multiply_checked((size_t)page.value, record_bytes,
                                      &offset) &&
         offset <= layout->usable_bytes[record_region] - record_bytes &&
         offset <= UINTPTR_MAX &&
         nalloc_uintptr_add_checked(layout->bases[record_region],
                                    (uintptr_t)offset, record);
}

static bool
nalloc_geometry_primary_target_unit_count(const nalloc_geometry_layout *layout,
                                          size_t *target_unit_count) {
  if (layout == NULL || target_unit_count == NULL || layout->page_size == 0U) {
    return false;
  }
  size_t count = 0U;
  return nalloc_size_add_checked(
             layout->usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] /
                 layout->page_size,
             layout->usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] /
                 layout->page_size,
             &count) &&
         nalloc_size_add_checked(
             count,
             layout->usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] /
                 layout->page_size,
             &count) &&
         nalloc_size_add_checked(
             count,
             layout->usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST] /
                 layout->page_size,
             &count) &&
         nalloc_size_add_checked(
             count,
             layout->usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY] /
                 layout->page_size,
             target_unit_count);
}

static bool nalloc_geometry_commit_target_is_supported(
    nalloc_geometry_region_kind target_region) {
  return target_region == NALLOC_GEOMETRY_REGION_LIFECYCLE ||
         target_region == NALLOC_GEOMETRY_REGION_CHUNK ||
         target_region == NALLOC_GEOMETRY_REGION_DESCRIPTOR ||
         target_region == NALLOC_GEOMETRY_REGION_MANIFEST ||
         target_region == NALLOC_GEOMETRY_REGION_REGISTRY;
}

bool nalloc_geometry_layout_commit_location_checked(
    const nalloc_geometry_layout *layout,
    nalloc_geometry_region_kind target_region, uintptr_t target_address,
    nalloc_geometry_commit_location *location) {
  if (layout == NULL || location == NULL ||
      !nalloc_geometry_commit_target_is_supported(target_region) ||
      !nalloc_size_is_power_of_two(layout->page_size) ||
      layout->bases[target_region] == 0U ||
      layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] == 0U ||
      layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] == 0U ||
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] <
          NALLOC_METADATA_COMMIT_RECORD_BYTES ||
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] <
          NALLOC_METADATA_COMMIT_RECORD_BYTES ||
      target_address < layout->bases[target_region]) {
    return false;
  }
  const uintptr_t target_offset_raw =
      target_address - layout->bases[target_region];
  if (target_offset_raw >= layout->usable_bytes[target_region] ||
      target_offset_raw > SIZE_MAX) {
    return false;
  }
  const size_t target_offset = (size_t)target_offset_raw;
  const size_t target_unit = target_offset / layout->page_size;
  const size_t lifecycle_units =
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] /
      layout->page_size;
  const size_t chunk_units =
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] / layout->page_size;
  const size_t descriptor_units =
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] /
      layout->page_size;
  const size_t manifest_units =
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST] / layout->page_size;
  size_t state_index = target_unit;
  if (target_region == NALLOC_GEOMETRY_REGION_CHUNK) {
    if (!nalloc_size_add_checked(lifecycle_units, target_unit, &state_index)) {
      return false;
    }
  } else if (target_region == NALLOC_GEOMETRY_REGION_DESCRIPTOR) {
    size_t descriptor_offset = 0U;
    if (!nalloc_size_add_checked(lifecycle_units, chunk_units,
                                 &descriptor_offset) ||
        !nalloc_size_add_checked(descriptor_offset, target_unit,
                                 &state_index)) {
      return false;
    }
  } else if (target_region == NALLOC_GEOMETRY_REGION_MANIFEST) {
    size_t manifest_offset = 0U;
    if (!nalloc_size_add_checked(lifecycle_units, chunk_units,
                                 &manifest_offset) ||
        !nalloc_size_add_checked(manifest_offset, descriptor_units,
                                 &manifest_offset) ||
        !nalloc_size_add_checked(manifest_offset, target_unit, &state_index)) {
      return false;
    }
  } else if (target_region == NALLOC_GEOMETRY_REGION_REGISTRY) {
    size_t registry_offset = 0U;
    if (!nalloc_size_add_checked(lifecycle_units, chunk_units,
                                 &registry_offset) ||
        !nalloc_size_add_checked(registry_offset, descriptor_units,
                                 &registry_offset) ||
        !nalloc_size_add_checked(registry_offset, manifest_units,
                                 &registry_offset) ||
        !nalloc_size_add_checked(registry_offset, target_unit, &state_index)) {
      return false;
    }
  }

  size_t state_offset = 0U;
  size_t root_offset = 0U;
  if (!nalloc_size_multiply_checked(
          state_index, NALLOC_METADATA_COMMIT_RECORD_BYTES, &state_offset) ||
      state_offset > layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] -
                         NALLOC_METADATA_COMMIT_RECORD_BYTES) {
    return false;
  }
  const size_t state_page_offset = state_offset & ~(layout->page_size - 1U);
  const size_t root_index = state_page_offset / layout->page_size;
  if (!nalloc_size_multiply_checked(
          root_index, NALLOC_METADATA_COMMIT_RECORD_BYTES, &root_offset) ||
      root_offset > layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] -
                        NALLOC_METADATA_COMMIT_RECORD_BYTES) {
    return false;
  }
  const size_t target_page_offset = target_offset & ~(layout->page_size - 1U);
  if (state_offset > UINTPTR_MAX || state_page_offset > UINTPTR_MAX ||
      root_offset > UINTPTR_MAX || target_page_offset > UINTPTR_MAX ||
      !nalloc_uintptr_add_checked(layout->bases[target_region],
                                  (uintptr_t)target_page_offset,
                                  &location->target_page) ||
      !nalloc_uintptr_add_checked(
          layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE],
          (uintptr_t)state_page_offset, &location->state_page) ||
      !nalloc_uintptr_add_checked(
          layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE],
          (uintptr_t)state_offset, &location->state_record) ||
      !nalloc_uintptr_add_checked(
          layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT],
          (uintptr_t)root_offset, &location->root_record)) {
    return false;
  }
  return true;
}

// Record address and hierarchy indices deliberately retain their arithmetic
// domain types in this internal mapper.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static bool nalloc_geometry_layout_deep_commit_location_checked(
    const nalloc_geometry_layout *layout,
    nalloc_geometry_region_kind target_region,
    nalloc_geometry_region_kind state_region, uintptr_t record,
    size_t state_unit, size_t root_unit_base,
    nalloc_geometry_deep_commit_location *location) {
  if (layout == NULL || location == NULL ||
      !nalloc_size_is_power_of_two(layout->page_size) ||
      target_region >= NALLOC_GEOMETRY_REGION_COUNT ||
      state_region >= NALLOC_GEOMETRY_REGION_COUNT ||
      layout->bases[target_region] == 0U || layout->bases[state_region] == 0U ||
      layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] == 0U ||
      layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] == 0U ||
      layout->usable_bytes[state_region] <
          NALLOC_METADATA_COMMIT_RECORD_BYTES ||
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] <
          NALLOC_METADATA_COMMIT_RECORD_BYTES ||
      layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] <
          NALLOC_METADATA_COMMIT_RECORD_BYTES ||
      record < layout->bases[target_region]) {
    return false;
  }
  const uintptr_t target_offset_raw = record - layout->bases[target_region];
  if (target_offset_raw >= layout->usable_bytes[target_region] ||
      target_offset_raw > SIZE_MAX) {
    return false;
  }
  const size_t target_offset = (size_t)target_offset_raw;
  size_t state_offset = 0U;
  if (!nalloc_size_multiply_checked(
          state_unit, NALLOC_METADATA_COMMIT_RECORD_BYTES, &state_offset) ||
      state_offset > layout->usable_bytes[state_region] -
                         NALLOC_METADATA_COMMIT_RECORD_BYTES) {
    return false;
  }
  const size_t state_page_offset = state_offset & ~(layout->page_size - 1U);
  const size_t state_page_index = state_page_offset / layout->page_size;
  size_t root_index = 0U;
  size_t root_offset = 0U;
  if (!nalloc_size_add_checked(root_unit_base, state_page_index, &root_index) ||
      !nalloc_size_multiply_checked(
          root_index, NALLOC_METADATA_COMMIT_RECORD_BYTES, &root_offset) ||
      root_offset > layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] -
                        NALLOC_METADATA_COMMIT_RECORD_BYTES) {
    return false;
  }
  const size_t root_page_offset = root_offset & ~(layout->page_size - 1U);
  const size_t root_page_index = root_page_offset / layout->page_size;
  size_t top_offset = 0U;
  if (!nalloc_size_multiply_checked(
          root_page_index, NALLOC_METADATA_COMMIT_RECORD_BYTES, &top_offset) ||
      top_offset > layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] -
                       NALLOC_METADATA_COMMIT_RECORD_BYTES) {
    return false;
  }
  const size_t target_page_offset = target_offset & ~(layout->page_size - 1U);
  nalloc_geometry_deep_commit_location candidate = {.record = record};
  if (target_page_offset > UINTPTR_MAX || state_page_offset > UINTPTR_MAX ||
      state_offset > UINTPTR_MAX || root_page_offset > UINTPTR_MAX ||
      root_offset > UINTPTR_MAX || top_offset > UINTPTR_MAX ||
      !nalloc_uintptr_add_checked(layout->bases[target_region],
                                  (uintptr_t)target_page_offset,
                                  &candidate.target_page) ||
      !nalloc_uintptr_add_checked(layout->bases[state_region],
                                  (uintptr_t)state_page_offset,
                                  &candidate.state_page) ||
      !nalloc_uintptr_add_checked(layout->bases[state_region],
                                  (uintptr_t)state_offset,
                                  &candidate.state_record) ||
      !nalloc_uintptr_add_checked(
          layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE],
          (uintptr_t)root_page_offset, &candidate.root_page) ||
      !nalloc_uintptr_add_checked(
          layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE],
          (uintptr_t)root_offset, &candidate.root_record) ||
      !nalloc_uintptr_add_checked(
          layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT],
          (uintptr_t)top_offset, &candidate.top_record)) {
    return false;
  }
  *location = candidate;
  return true;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

bool nalloc_geometry_layout_run_commit_location_checked(
    const nalloc_geometry_layout *layout, nalloc_page_id page,
    nalloc_geometry_run_commit_location *location) {
  uintptr_t record = 0U;
  size_t primary_target_units = 0U;
  if (!nalloc_geometry_layout_run_record_checked(layout, page, &record) ||
      !nalloc_geometry_primary_target_unit_count(layout,
                                                 &primary_target_units)) {
    return false;
  }
  const size_t target_unit =
      (size_t)((record - layout->bases[NALLOC_GEOMETRY_REGION_RUN]) /
               layout->page_size);
  return nalloc_geometry_layout_deep_commit_location_checked(
      layout, NALLOC_GEOMETRY_REGION_RUN,
      NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE, record, target_unit,
      primary_target_units, location);
}

bool nalloc_geometry_layout_slab_commit_location_checked(
    const nalloc_geometry_layout *layout,
    nalloc_geometry_region_kind record_region, nalloc_page_id page,
    nalloc_geometry_slab_commit_location *location) {
  uintptr_t record = 0U;
  size_t primary_target_units = 0U;
  if (!nalloc_geometry_layout_slab_record_checked(layout, record_region, page,
                                                  &record) ||
      !nalloc_geometry_primary_target_unit_count(layout,
                                                 &primary_target_units) ||
      layout->page_size == 0U) {
    return false;
  }
  const size_t target_unit =
      (size_t)((record - layout->bases[record_region]) / layout->page_size);
  size_t state_unit = target_unit;
  if (record_region == NALLOC_GEOMETRY_REGION_REMOTE &&
      !nalloc_size_add_checked(
          layout->usable_bytes[NALLOC_GEOMETRY_REGION_LOCAL] /
              layout->page_size,
          target_unit, &state_unit)) {
    return false;
  }
  size_t root_unit_base = 0U;
  if (!nalloc_size_add_checked(
          primary_target_units,
          layout->usable_bytes[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE] /
              layout->page_size,
          &root_unit_base)) {
    return false;
  }
  return nalloc_geometry_layout_deep_commit_location_checked(
      layout, record_region, NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE, record,
      state_unit, root_unit_base, location);
}

static bool nalloc_uintptr_to_size(uintptr_t value, size_t *result) {
  if (result == NULL ||
      (sizeof(size_t) < sizeof(uintptr_t) && value > (uintptr_t)SIZE_MAX)) {
    return false;
  }
  *result = (size_t)value;
  return true;
}

static NALLOC_NOINLINE NALLOC_COLD bool nalloc_geometry_region_sizes(
    nalloc_geometry_dimensions dimensions, size_t page_size,
    size_t usable_bytes[NALLOC_GEOMETRY_REGION_COUNT]) {
  size_t descriptor_bytes = 0U;
  if (!nalloc_uintptr_to_size(dimensions.window_bytes,
                              &usable_bytes[NALLOC_GEOMETRY_REGION_PAYLOAD]) ||
      !nalloc_uintptr_to_size(dimensions.descriptor_bytes, &descriptor_bytes) ||
      !nalloc_size_align_up_checked(
          descriptor_bytes, page_size,
          &usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR]) ||
      !nalloc_size_multiply_checked(
          (size_t)dimensions.page_count, NALLOC_GEOMETRY_LOCAL_RECORD_BYTES,
          &usable_bytes[NALLOC_GEOMETRY_REGION_LOCAL]) ||
      !nalloc_size_multiply_checked(
          (size_t)dimensions.page_count, NALLOC_GEOMETRY_REMOTE_RECORD_BYTES,
          &usable_bytes[NALLOC_GEOMETRY_REGION_REMOTE]) ||
      !nalloc_size_multiply_checked(
          (size_t)dimensions.page_count, NALLOC_GEOMETRY_RUN_RECORD_BYTES,
          &usable_bytes[NALLOC_GEOMETRY_REGION_RUN])) {
    return false;
  }
  size_t manifest_bytes = 0U;
  if (!nalloc_size_multiply_checked(
          (size_t)NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT,
          NALLOC_GEOMETRY_MANIFEST_RECORD_BYTES, &manifest_bytes) ||
      !nalloc_size_align_up_checked(
          manifest_bytes, page_size,
          &usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST])) {
    return false;
  }
  size_t registry_bytes = 0U;
  if (!nalloc_size_multiply_checked(
          (size_t)NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT,
          NALLOC_GEOMETRY_REGISTRY_RECORD_BYTES, &registry_bytes) ||
      !nalloc_size_align_up_checked(
          registry_bytes, page_size,
          &usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY])) {
    return false;
  }
  size_t chunk_shard_stride = 0U;
  size_t chunk_shard_count = 0U;
  if (!nalloc_geometry_chunk_shard_stride(page_size, &chunk_shard_stride) ||
      !nalloc_size_add_checked((size_t)dimensions.chunk_count,
                               (size_t)NALLOC_GEOMETRY_CHUNK_RECORD_GROUP - 1U,
                               &chunk_shard_count)) {
    return false;
  }
  chunk_shard_count /= NALLOC_GEOMETRY_CHUNK_RECORD_GROUP;
  if (!nalloc_size_multiply_checked(
          chunk_shard_count, chunk_shard_stride,
          &usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK]) ||
      !nalloc_size_multiply_checked(
          (size_t)dimensions.chunk_count, NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES,
          &usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE])) {
    return false;
  }
  for (uint8_t index = NALLOC_GEOMETRY_REGION_LOCAL;
       index <= NALLOC_GEOMETRY_REGION_LIFECYCLE; ++index) {
    size_t aligned_bytes = 0U;
    if (!nalloc_size_align_up_checked(usable_bytes[index], page_size,
                                      &aligned_bytes)) {
      return false;
    }
    usable_bytes[index] = aligned_bytes;
  }

  const size_t run_target_unit_count =
      usable_bytes[NALLOC_GEOMETRY_REGION_RUN] / page_size;
  size_t run_commit_state_bytes = 0U;
  if (!nalloc_size_multiply_checked(run_target_unit_count,
                                    NALLOC_METADATA_COMMIT_RECORD_BYTES,
                                    &run_commit_state_bytes) ||
      !nalloc_size_align_up_checked(
          run_commit_state_bytes, page_size,
          &usable_bytes[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE])) {
    return false;
  }

  size_t slab_target_unit_count = 0U;
  size_t slab_commit_state_bytes = 0U;
  if (!nalloc_size_add_checked(
          usable_bytes[NALLOC_GEOMETRY_REGION_LOCAL] / page_size,
          usable_bytes[NALLOC_GEOMETRY_REGION_REMOTE] / page_size,
          &slab_target_unit_count) ||
      !nalloc_size_multiply_checked(slab_target_unit_count,
                                    NALLOC_METADATA_COMMIT_RECORD_BYTES,
                                    &slab_commit_state_bytes) ||
      !nalloc_size_align_up_checked(
          slab_commit_state_bytes, page_size,
          &usable_bytes[NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE])) {
    return false;
  }

  size_t target_unit_count = 0U;
  size_t commit_state_bytes = 0U;
  if (!nalloc_size_add_checked(
          usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] / page_size,
          usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] / page_size,
          &target_unit_count) ||
      !nalloc_size_add_checked(target_unit_count,
                               usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] /
                                   page_size,
                               &target_unit_count) ||
      !nalloc_size_add_checked(target_unit_count,
                               usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST] /
                                   page_size,
                               &target_unit_count) ||
      !nalloc_size_add_checked(target_unit_count,
                               usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY] /
                                   page_size,
                               &target_unit_count) ||
      !nalloc_size_add_checked(
          target_unit_count,
          usable_bytes[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE] / page_size,
          &target_unit_count) ||
      !nalloc_size_add_checked(
          target_unit_count,
          usable_bytes[NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE] / page_size,
          &target_unit_count) ||
      !nalloc_size_multiply_checked(target_unit_count,
                                    NALLOC_METADATA_COMMIT_RECORD_BYTES,
                                    &commit_state_bytes) ||
      !nalloc_size_align_up_checked(
          commit_state_bytes, page_size,
          &usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE])) {
    return false;
  }
  const size_t commit_state_unit_count =
      usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] / page_size;
  size_t commit_root_bytes = 0U;
  return nalloc_size_multiply_checked(commit_state_unit_count,
                                      NALLOC_METADATA_COMMIT_RECORD_BYTES,
                                      &commit_root_bytes) &&
         nalloc_size_align_up_checked(
             commit_root_bytes, page_size,
             &usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT]);
}

static NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_geometry_layout_initialize_commit_root(const nalloc_vm_backend *backend,
                                              nalloc_geometry_layout *layout) {
  const uintptr_t root = layout->bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT];
  const size_t bytes = layout->usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT];
  const nalloc_vm_status status = nalloc_vm_commit(backend, root, bytes);
  if (status != NALLOC_VM_OK) {
    return status;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_metadata_commit_record *const records =
      (nalloc_metadata_commit_record *)root;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_metadata_commit_array_initialize(
             records, bytes / NALLOC_METADATA_COMMIT_RECORD_BYTES)
             ? NALLOC_VM_OK
             : NALLOC_VM_UNSUPPORTED;
}

static NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_geometry_layout_release_regions(const nalloc_vm_backend *backend,
                                       nalloc_geometry_layout *layout) {
  nalloc_vm_status first_failure = NALLOC_VM_OK;
  for (uint8_t remaining = NALLOC_GEOMETRY_REGION_COUNT; remaining > 0U;
       --remaining) {
    const uint8_t index = (uint8_t)(remaining - 1U);
    if (layout->reservations[index].base == 0U) {
      continue;
    }
    const nalloc_vm_status status =
        nalloc_vm_release(backend, &layout->reservations[index]);
    if (status == NALLOC_VM_OK) {
      layout->bases[index] = 0U;
      layout->usable_bytes[index] = 0U;
    } else if (first_failure == NALLOC_VM_OK) {
      first_failure = status;
    }
  }
  return first_failure;
}

static NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_geometry_layout_reserve_region(const nalloc_vm_backend *backend,
                                      nalloc_geometry_region_kind region_kind,
                                      size_t page_size, size_t alignment,
                                      nalloc_geometry_layout *layout) {
  if (!nalloc_geometry_region_kind_is_valid(region_kind)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  size_t with_leading_guard = 0U;
  size_t reservation_bytes = 0U;
  if (!nalloc_size_add_checked(layout->usable_bytes[region_kind], alignment,
                               &with_leading_guard) ||
      !nalloc_size_add_checked(with_leading_guard, page_size,
                               &reservation_bytes)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  nalloc_vm_region reservation = {0};
  nalloc_vm_status status =
      nalloc_vm_reserve(backend, reservation_bytes, alignment, &reservation);
  uintptr_t usable_base = 0U;
  if (status == NALLOC_VM_OK &&
      (!nalloc_uintptr_add_checked(reservation.base, (uintptr_t)alignment,
                                   &usable_base) ||
       usable_base % alignment != 0U)) {
    status = NALLOC_VM_SYSTEM_ERROR;
  }
  if (status != NALLOC_VM_OK) {
    if (reservation.base != 0U) {
      layout->reservations[region_kind] = reservation;
    }
    return status;
  }
  layout->reservations[region_kind] = reservation;
  layout->bases[region_kind] = usable_base;
  return NALLOC_VM_OK;
}

static NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_geometry_layout_try_profile(const nalloc_vm_backend *backend,
                                   nalloc_geometry_profile profile,
                                   nalloc_vm_info info,
                                   nalloc_geometry_layout *layout) {
  nalloc_geometry_dimensions dimensions;
  if (!nalloc_geometry_dimensions_calculate(profile, info.page_size,
                                            &dimensions) ||
      !nalloc_geometry_region_sizes(dimensions, info.page_size,
                                    layout->usable_bytes)) {
    return NALLOC_VM_UNSUPPORTED;
  }
  layout->page_size = info.page_size;
  layout->huge_page_size = info.huge_page_size;
  layout->vm_capabilities = info.capabilities;
  size_t chunk_alignment = 0U;
  if (!nalloc_size_multiply_checked(info.page_size, NALLOC_CHUNK_PAGES,
                                    &chunk_alignment)) {
    return NALLOC_VM_UNSUPPORTED;
  }
  const size_t payload_alignment =
      info.page_size == NALLOC_LARGE_ZONE_PAGE_BYTES
          ? (size_t)NALLOC_LARGE_ZONE_MAX_BYTES
          : chunk_alignment;
  if (!nalloc_size_is_power_of_two(payload_alignment) ||
      payload_alignment < chunk_alignment ||
      payload_alignment % chunk_alignment != 0U) {
    return NALLOC_VM_UNSUPPORTED;
  }

  nalloc_vm_status operation_status = NALLOC_VM_OK;
  for (uint8_t index = 0U; index < NALLOC_GEOMETRY_REGION_COUNT; ++index) {
    const size_t alignment = index == NALLOC_GEOMETRY_REGION_PAYLOAD
                                 ? payload_alignment
                                 : info.page_size;
    operation_status = nalloc_geometry_layout_reserve_region(
        backend, index, info.page_size, alignment, layout);
    if (operation_status != NALLOC_VM_OK) {
      break;
    }
  }

  if (operation_status == NALLOC_VM_OK) {
    const nalloc_geometry_config geometry_config = {
        profile,
        info.page_size,
        layout->bases[NALLOC_GEOMETRY_REGION_PAYLOAD],
        layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR],
    };
    if (!nalloc_geometry_configure(geometry_config, &layout->geometry)) {
      operation_status = NALLOC_VM_SYSTEM_ERROR;
    }
  }
  if (operation_status == NALLOC_VM_OK) {
    layout->ordinary_chunk_count = layout->geometry.chunk_count;
    if (info.page_size == NALLOC_LARGE_ZONE_PAGE_BYTES) {
      const nalloc_large_partition_record *const partition =
          nalloc_large_partition_record_checked(profile);
      if (partition == NULL ||
          partition->chunk_count != layout->geometry.chunk_count ||
          !nalloc_large_partition_is_canonical(
              profile, partition, nalloc_large_partition_zone_spans[profile])) {
        operation_status = NALLOC_VM_SYSTEM_ERROR;
      } else {
        layout->ordinary_chunk_count = partition->ordinary_chunk_count;
      }
    }
  }
  if (operation_status == NALLOC_VM_OK) {
    operation_status =
        nalloc_geometry_layout_initialize_commit_root(backend, layout);
  }
  if (operation_status == NALLOC_VM_OK) {
    return NALLOC_VM_OK;
  }

  layout->geometry = (nalloc_geometry){0};
  layout->ordinary_chunk_count = 0U;
  const nalloc_vm_status cleanup_status =
      nalloc_geometry_layout_release_regions(backend, layout);
  if (cleanup_status != NALLOC_VM_OK) {
    return cleanup_status;
  }
  *layout = (nalloc_geometry_layout){0};
  return operation_status;
}

nalloc_vm_status
nalloc_geometry_layout_bootstrap(const nalloc_vm_backend *backend,
                                 nalloc_geometry_profile preferred_profile,
                                 nalloc_geometry_layout *layout) {
  if (layout == NULL || preferred_profile >= NALLOC_GEOMETRY_PROFILE_COUNT ||
      nalloc_geometry_layout_has_reservations(layout)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  *layout = (nalloc_geometry_layout){0};
  nalloc_vm_info info;
  const nalloc_vm_status query_status = nalloc_vm_query(backend, &info);
  if (query_status != NALLOC_VM_OK) {
    return query_status;
  }

  nalloc_vm_status last_status = NALLOC_VM_OUT_OF_MEMORY;
  for (uint8_t profile = preferred_profile;
       profile < NALLOC_GEOMETRY_PROFILE_COUNT; ++profile) {
    nalloc_geometry_layout candidate = {0};
    last_status =
        nalloc_geometry_layout_try_profile(backend, profile, info, &candidate);
    if (last_status == NALLOC_VM_OK) {
      *layout = candidate;
      return NALLOC_VM_OK;
    }
    if (nalloc_geometry_layout_has_reservations(&candidate)) {
      *layout = candidate;
      return last_status;
    }
    if (last_status != NALLOC_VM_OUT_OF_MEMORY &&
        last_status != NALLOC_VM_SYSTEM_ERROR) {
      return last_status;
    }
  }
  return last_status;
}

nalloc_vm_status
nalloc_geometry_layout_release(const nalloc_vm_backend *backend,
                               nalloc_geometry_layout *layout) {
  if (layout == NULL || !nalloc_geometry_layout_has_reservations(layout)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  layout->geometry = (nalloc_geometry){0};
  layout->ordinary_chunk_count = 0U;
  const nalloc_vm_status status =
      nalloc_geometry_layout_release_regions(backend, layout);
  if (!nalloc_geometry_layout_has_reservations(layout)) {
    *layout = (nalloc_geometry_layout){0};
  }
  return status;
}
