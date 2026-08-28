#include "nalloc/internal/allocation_statistics.h"

#include <limits.h>

#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/large_plane.h"
#include "nalloc/internal/metadata_plane.h"

static bool nalloc_statistics_add(uint64_t *total, uint64_t value) {
  if (total == NULL || value > UINT64_MAX - *total) {
    return false;
  }
  *total += value;
  return true;
}

static bool nalloc_statistics_add_product(uint64_t *total, uint64_t count,
                                          uint64_t bytes) {
  return bytes == 0U || count <= UINT64_MAX / bytes
             ? nalloc_statistics_add(total, count * bytes)
             : false;
}

static bool
nalloc_statistics_page_is_available(const nalloc_chunk_page_bitmap *bitmap,
                                    uint16_t page) {
  return (bitmap->free_words[page / UINT16_C(64)] &
          (UINT64_C(1) << (page % UINT16_C(64)))) != 0U;
}

static bool
nalloc_statistics_span_matches(const nalloc_chunk_page_bitmap *bitmap,
                               const nalloc_page_descriptor *descriptors,
                               uint16_t first, uint16_t page_count,
                               nalloc_page_descriptor descriptor) {
  if (page_count == 0U || first >= bitmap->valid_page_count ||
      page_count > (uint16_t)(bitmap->valid_page_count - first)) {
    return false;
  }
  for (uint16_t offset = 0U; offset < page_count; ++offset) {
    const uint16_t page = (uint16_t)(first + offset);
    if (nalloc_statistics_page_is_available(bitmap, page) ||
        nalloc_page_descriptor_raw(descriptors[page]) !=
            nalloc_page_descriptor_raw(descriptor)) {
      return false;
    }
  }
  return true;
}

static bool nalloc_statistics_add_slab(
    const nalloc_allocation_runtime *runtime, const nalloc_owner_domain *owner,
    nalloc_page_id anchor, nalloc_page_descriptor descriptor,
    const nalloc_chunk_page_bitmap *bitmap,
    const nalloc_page_descriptor *descriptors, uint16_t local,
    nalloc_allocation_owner_statistics *statistics, uint16_t *page_count) {
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_checked(size_class);
  nalloc_slab_snapshot snapshot;
  if (record == NULL ||
      nalloc_page_descriptor_slab_anchor(descriptor).value != local ||
      nalloc_slab_snapshot_checked(runtime->small->layout, owner->arena.owner,
                                   anchor,
                                   &snapshot) != NALLOC_SLAB_PROBE_READY ||
      !nalloc_statistics_span_matches(bitmap, descriptors, local,
                                      record->slab_pages, descriptor) ||
      !nalloc_statistics_add(&statistics->small_slab_count, UINT64_C(1)) ||
      !nalloc_statistics_add(&statistics->small_live_objects, snapshot.live) ||
      !nalloc_statistics_add(&statistics->small_remote_pending_objects,
                             snapshot.remote_pending) ||
      !nalloc_statistics_add_product(&statistics->small_live_usable_bytes,
                                     snapshot.live,
                                     nalloc_size_class_size(record)) ||
      !nalloc_statistics_add(&statistics->described_payload_pages,
                             record->slab_pages) ||
      !nalloc_statistics_add(&statistics->committed_payload_pages,
                             record->slab_pages)) {
    return false;
  }
  *page_count = record->slab_pages;
  return true;
}

static bool nalloc_statistics_mark_coverage(uint64_t coverage[8],
                                            uint16_t first,
                                            uint16_t page_count) {
  if (page_count == 0U || first >= NALLOC_CHUNK_PAGES ||
      page_count > (uint16_t)(NALLOC_CHUNK_PAGES - first)) {
    return false;
  }
  for (uint16_t page = first; page < (uint16_t)(first + page_count); ++page) {
    const uint8_t word = (uint8_t)(page / UINT16_C(64));
    const uint64_t bit = UINT64_C(1) << (page % UINT16_C(64));
    if ((coverage[word] & bit) != 0U) {
      return false;
    }
    coverage[word] |= bit;
  }
  return true;
}

static bool nalloc_statistics_add_unit_slab_medium(
    const nalloc_allocation_runtime *runtime, const nalloc_owner_domain *owner,
    uint8_t entry, const nalloc_chunk_page_bitmap *bitmap,
    nalloc_chunk_id chunk, nalloc_allocation_owner_statistics *statistics) {
  nalloc_page_id anchor = nalloc_page_id_invalid();
  uintptr_t descriptor_address = 0U;
  nalloc_unit_slab_plane_records records;
  uint64_t returned_words[NALLOC_UNIT_SLAB_WORDS];
  nalloc_unit_slab_drain_summary returned;
  if (!nalloc_geometry_chunk_first_page_checked(
          &runtime->small->layout->geometry, chunk, &anchor) ||
      !nalloc_geometry_descriptor_checked(&runtime->small->layout->geometry,
                                          anchor, &descriptor_address) ||
      !nalloc_unit_slab_plane_resolve(runtime->small->layout, anchor,
                                      &records) ||
      !nalloc_owner_token_equal(records.head->owner, owner->arena.owner) ||
      records.head->generation != owner->arena.entries[entry].generation ||
      records.head->cell_count != bitmap->valid_page_count ||
      !nalloc_unit_slab_returns_snapshot_checked(records.local, records.remote,
                                                 records.head->cell_count,
                                                 returned_words, &returned) ||
      returned.overlap || returned.out_of_shape) {
    return false;
  }
  // The isolated entry and canonical group head prove descriptor accessibility.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor *const descriptors =
      (const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  uint64_t coverage[NALLOC_UNIT_SLAB_WORDS] = {0};
  for (uint16_t local = 0U; local < bitmap->valid_page_count; ++local) {
    const nalloc_page_descriptor descriptor = descriptors[local];
    if (nalloc_page_descriptor_kind(descriptor) == NALLOC_PAGE_KIND_RETAINED) {
      if (nalloc_statistics_page_is_available(bitmap, local) &&
          !nalloc_statistics_add(&statistics->ordinary_retained_pages,
                                 UINT64_C(1))) {
        return false;
      }
      continue;
    }
    const nalloc_page_id page = nalloc_page_id_make(anchor.value + local);
    nalloc_page_descriptor resolved;
    if (nalloc_page_descriptor_kind(descriptor) !=
            NALLOC_PAGE_KIND_PREPARED_RUN ||
        !nalloc_prepared_run_descriptor_resolve(runtime->small->layout, page,
                                                &resolved) ||
        nalloc_page_descriptor_raw(resolved) !=
            nalloc_page_descriptor_raw(descriptor)) {
      return false;
    }
    const uint16_t page_count =
        (uint16_t)nalloc_page_descriptor_prepared_run_page_count(descriptor);
    const bool pending = (returned_words[local / UINT16_C(64)] &
                          (UINT64_C(1) << (local % UINT16_C(64)))) != 0U;
    const uint64_t requested =
        nalloc_page_descriptor_prepared_run_requested_size(descriptor);
    const uint64_t usable =
        (uint64_t)page_count * runtime->small->layout->page_size;
    if (!nalloc_statistics_mark_coverage(coverage, local, page_count) ||
        !nalloc_chunk_page_bitmap_run_is_allocated(
            bitmap, nalloc_chunk_page_id_make(local), page_count) ||
        !nalloc_statistics_add(pending ? &statistics->medium_remote_pending_runs
                                       : &statistics->medium_live_runs,
                               UINT64_C(1)) ||
        (!pending &&
         (!nalloc_statistics_add(&statistics->medium_live_requested_bytes,
                                 requested) ||
          !nalloc_statistics_add(&statistics->medium_live_usable_bytes,
                                 usable)))) {
      return false;
    }
  }
  for (uint16_t local = 0U; local < bitmap->valid_page_count; ++local) {
    const bool covered = (coverage[local / UINT16_C(64)] &
                          (UINT64_C(1) << (local % UINT16_C(64)))) != 0U;
    if (covered && nalloc_statistics_page_is_available(bitmap, local)) {
      return false;
    }
  }
  return nalloc_statistics_add(&statistics->described_payload_pages,
                               bitmap->valid_page_count) &&
         nalloc_statistics_add(&statistics->committed_payload_pages,
                               bitmap->valid_page_count);
}

static bool nalloc_statistics_add_described_chunk(
    const nalloc_allocation_runtime *runtime, const nalloc_owner_domain *owner,
    const nalloc_chunk_page_bitmap *bitmap, nalloc_chunk_id chunk,
    nalloc_allocation_owner_statistics *statistics) {
  nalloc_page_id first = nalloc_page_id_invalid();
  uintptr_t descriptor_address = 0U;
  if (!nalloc_geometry_chunk_first_page_checked(
          &runtime->small->layout->geometry, chunk, &first) ||
      !nalloc_geometry_descriptor_checked(&runtime->small->layout->geometry,
                                          first, &descriptor_address)) {
    return false;
  }
  // The arena's described bit and canonical check prove accessibility.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor *const descriptors =
      (const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  uint16_t local = 0U;
  while (local < bitmap->valid_page_count) {
    const nalloc_page_descriptor descriptor = descriptors[local];
    const nalloc_page_kind kind = nalloc_page_descriptor_kind(descriptor);
    const bool available = nalloc_statistics_page_is_available(bitmap, local);
    if (kind == NALLOC_PAGE_KIND_UNUSED) {
      if (!available &&
          !nalloc_statistics_add(&statistics->ordinary_unresolved_pages,
                                 UINT64_C(1))) {
        return false;
      }
      ++local;
      continue;
    }
    if (kind == NALLOC_PAGE_KIND_RETAINED) {
      if (!available ||
          !nalloc_statistics_add(&statistics->ordinary_retained_pages,
                                 UINT64_C(1)) ||
          !nalloc_statistics_add(&statistics->committed_payload_pages,
                                 UINT64_C(1))) {
        return false;
      }
      ++local;
      continue;
    }
    if (kind == NALLOC_PAGE_KIND_QUARANTINED) {
      if (available ||
          !nalloc_statistics_add(&statistics->ordinary_quarantined_pages,
                                 UINT64_C(1))) {
        return false;
      }
      ++local;
      continue;
    }

    uint16_t span_pages = 0U;
    const nalloc_page_id page = nalloc_page_id_make(first.value + local);
    const bool added =
        kind == NALLOC_PAGE_KIND_SLAB &&
        nalloc_statistics_add_slab(runtime, owner, page, descriptor, bitmap,
                                   descriptors, local, statistics, &span_pages);
    if (!added) {
      return false;
    }
    local = (uint16_t)(local + span_pages);
  }
  return true;
}

bool nalloc_allocation_owner_statistics_snapshot_checked(
    const nalloc_allocation_runtime *runtime, const nalloc_owner_domain *owner,
    nalloc_allocation_owner_statistics *statistics) {
  if (statistics == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_owner_domain_is_canonical(owner, runtime->small->pool,
                                        runtime->small->layout) ||
      !nalloc_owner_domain_is_registered(owner)) {
    return false;
  }
  nalloc_allocation_owner_statistics candidate = {0};
  candidate.chunk_count = owner->arena.chunk_count;
  for (uint8_t entry = 0U; entry < owner->arena.chunk_count; ++entry) {
    uintptr_t bitmap_address = 0U;
    if (!nalloc_geometry_layout_chunk_record_checked(
            runtime->small->layout, owner->arena.entries[entry].chunk,
            &bitmap_address)) {
      return false;
    }
    // Owned chunk lifecycle proves this external bitmap accessible.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const nalloc_chunk_page_bitmap *const bitmap =
        (const nalloc_chunk_page_bitmap *)bitmap_address;
    // NOLINTEND(performance-no-int-to-ptr)
    const uint16_t available = nalloc_chunk_page_bitmap_available(bitmap);
    if (!nalloc_statistics_add(&candidate.ordinary_available_pages,
                               available)) {
      return false;
    }
    const bool described = (owner->arena.described_chunk_mask &
                            (uint8_t)(UINT8_C(1) << entry)) != 0U;
    if (described) {
      const bool isolated = (owner->arena.isolated_chunk_mask &
                             (uint8_t)(UINT8_C(1) << entry)) != 0U;
      if (!(isolated ? nalloc_statistics_add_unit_slab_medium(
                           runtime, owner, entry, bitmap,
                           owner->arena.entries[entry].chunk, &candidate)
                     : nalloc_statistics_add_described_chunk(
                           runtime, owner, bitmap,
                           owner->arena.entries[entry].chunk, &candidate))) {
        return false;
      }
    } else if (!nalloc_statistics_add(
                   &candidate.ordinary_unresolved_pages,
                   (uint64_t)(bitmap->valid_page_count - available))) {
      return false;
    }
  }
  *statistics = candidate;
  return true;
}

static bool
nalloc_statistics_large_anchor(const nalloc_geometry_layout *layout,
                               const nalloc_large_zone_snapshot *group,
                               uint16_t extent, nalloc_page_id *anchor) {
  const uint64_t chunk = (uint64_t)group->first_chunk.value +
                         (uint64_t)extent * group->stride_chunks;
  const uint64_t page = chunk << NALLOC_CHUNK_PAGE_SHIFT;
  if (anchor == NULL || extent >= group->extent_count || page > UINT32_MAX ||
      page >= layout->geometry.page_count) {
    return false;
  }
  *anchor = nalloc_page_id_make((uint32_t)page);
  return true;
}

static bool nalloc_statistics_large_extent_is_available(
    const nalloc_large_zone_snapshot *group, uint16_t extent) {
  return (group->available_words[extent / UINT16_C(64)] &
          (UINT64_C(1) << (extent % UINT16_C(64)))) != 0U;
}

static bool nalloc_statistics_large_start_is_returned(
    const nalloc_allocation_runtime *runtime, nalloc_owner_token owner,
    uint32_t generation, nalloc_page_id page, bool *returned) {
  if (returned == NULL) {
    return false;
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(page);
  const nalloc_page_id control = nalloc_page_id_make(
      (chunk.value << NALLOC_CHUNK_PAGE_SHIFT) + UINT32_C(1));
  nalloc_unit_slab_plane_records records;
  const uint16_t cell = nalloc_geometry_page_in_chunk_unchecked(page).value;
  if (!nalloc_unit_slab_plane_resolve(runtime->large->layout, control,
                                      &records) ||
      records.head->reserved8 != NALLOC_UNIT_SLAB_SHAPE_VARIABLE ||
      !nalloc_owner_token_equal(records.head->owner, owner) ||
      records.head->generation != generation ||
      cell >= records.head->cell_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(cell / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (cell % UINT16_C(64));
  *returned =
      ((records.local->returned_words[word] |
        nalloc_remote_bitmap_load_word_unchecked(records.remote, word)) &
       bit) != 0U;
  return true;
}

static bool nalloc_statistics_add_large_variable_prepared(
    const nalloc_allocation_runtime *runtime,
    const nalloc_large_zone_snapshot *group, nalloc_page_id first,
    const nalloc_large_head_record *marker_head,
    nalloc_large_head_snapshot marker_snapshot,
    nalloc_allocation_large_statistics *statistics) {
  nalloc_large_head_prepared_fields marker;
  nalloc_unit_slab_plane_records first_segment;
  if (!nalloc_large_head_prepared_fields_read(marker_head, marker_snapshot,
                                              &marker) ||
      marker.zone.value != group->zone.value ||
      marker.control.value != first.value + UINT32_C(1) ||
      !nalloc_unit_slab_plane_resolve(runtime->large->layout, marker.control,
                                      &first_segment) ||
      first_segment.head->reserved8 != NALLOC_UNIT_SLAB_SHAPE_VARIABLE ||
      !nalloc_owner_token_equal(first_segment.head->owner, marker.owner) ||
      first_segment.head->generation != marker_snapshot.generation) {
    return false;
  }
  const uint32_t container_pages =
      nalloc_large_zone_record_for(group->zone)->usable_pages;
  if (marker.committed_pages != container_pages ||
      container_pages >
          runtime->large->layout->geometry.page_count - first.value) {
    return false;
  }

  uint64_t live_pages = 0U;
  uint64_t live_runs = 0U;
  uint64_t described_pages = 0U;
  uint32_t offset = 0U;
  while (offset < container_pages) {
    const nalloc_page_id page = nalloc_page_id_make(first.value + offset);
    uintptr_t descriptor_address = 0U;
    if (!nalloc_geometry_descriptor_checked(&runtime->large->layout->geometry,
                                            page, &descriptor_address) ||
        !nalloc_metadata_page_is_ready(runtime->large->layout,
                                       NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                       descriptor_address)) {
      return false;
    }
    // Snapshot code deliberately reads separately mapped descriptor metadata.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const nalloc_page_descriptor raw =
        *(const nalloc_page_descriptor *)descriptor_address;
    // NOLINTEND(performance-no-int-to-ptr)
    if (nalloc_page_descriptor_raw(raw) == NALLOC_PAGE_KIND_RETAINED) {
      ++offset;
      continue;
    }
    nalloc_page_descriptor descriptor;
    if (!nalloc_prepared_run_descriptor_resolve(runtime->large->layout, page,
                                                &descriptor)) {
      return false;
    }
    const uint32_t pages =
        nalloc_page_descriptor_prepared_run_page_count(descriptor);
    if (pages > container_pages - offset ||
        !nalloc_statistics_add(&described_pages, pages)) {
      return false;
    }
    bool returned = false;
    if (!nalloc_statistics_large_start_is_returned(runtime, marker.owner,
                                                   marker_snapshot.generation,
                                                   page, &returned)) {
      return false;
    }
    if (!returned) {
      const uint64_t usable =
          (uint64_t)pages * runtime->large->layout->page_size;
      if (!nalloc_statistics_add(&live_runs, UINT64_C(1)) ||
          !nalloc_statistics_add(&live_pages, pages) ||
          !nalloc_statistics_add(
              &statistics->live_requested_bytes,
              nalloc_page_descriptor_prepared_run_requested_size(descriptor)) ||
          !nalloc_statistics_add(&statistics->live_usable_bytes, usable)) {
        return false;
      }
    }
    offset += pages;
  }

  if (!nalloc_statistics_add(&statistics->live_extents, live_runs) ||
      !nalloc_statistics_add(&statistics->described_payload_pages,
                             described_pages) ||
      !nalloc_statistics_add(&statistics->committed_payload_pages,
                             marker.committed_pages) ||
      !nalloc_statistics_add(&statistics->retained_payload_pages,
                             (uint64_t)marker.committed_pages - live_pages) ||
      (live_runs == 0U &&
       !nalloc_statistics_add(&statistics->retained_extents, UINT64_C(1)))) {
    return false;
  }
  return true;
}

static bool nalloc_statistics_add_large_prepared(
    const nalloc_allocation_runtime *runtime,
    const nalloc_large_zone_snapshot *group, uint16_t first_extent,
    nalloc_page_id first, const nalloc_large_head_record *marker_head,
    nalloc_large_head_snapshot marker_snapshot,
    nalloc_allocation_large_statistics *statistics, uint16_t *extent_count) {
  (void)first_extent;
  if (extent_count == NULL) {
    return false;
  }
  *extent_count = UINT16_C(1);
  return nalloc_statistics_add_large_variable_prepared(
      runtime, group, first, marker_head, marker_snapshot, statistics);
}

bool nalloc_allocation_large_statistics_snapshot_checked(
    const nalloc_allocation_runtime *runtime,
    nalloc_allocation_large_statistics *statistics) {
  if (statistics == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_large_pool_is_canonical(runtime->large->pool)) {
    return false;
  }
  nalloc_large_pool_components components;
  if (!nalloc_large_pool_resolve(runtime->large->pool, &components)) {
    return false;
  }
  nalloc_allocation_large_statistics candidate = {0};
  candidate.group_count = components.group_count;
  for (uint16_t group_index = 0U; group_index < components.group_count;
       ++group_index) {
    nalloc_large_zone_snapshot group;
    if (!nalloc_large_zone_group_snapshot_read(&components.groups[group_index],
                                               &group) ||
        !nalloc_statistics_add(&candidate.extent_capacity,
                               group.extent_count) ||
        !nalloc_statistics_add(&candidate.available_extents,
                               group.available_count)) {
      return false;
    }
    for (uint16_t extent = 0U; extent < group.extent_count; ++extent) {
      const bool available =
          nalloc_statistics_large_extent_is_available(&group, extent);
      nalloc_page_id anchor = nalloc_page_id_invalid();
      nalloc_large_head_record *head = NULL;
      if (!nalloc_statistics_large_anchor(runtime->small->layout, &group,
                                          extent, &anchor)) {
        return false;
      }
      if (!nalloc_large_plane_resolve(runtime->small->layout, anchor, &head)) {
        if (!available && !nalloc_statistics_add(&candidate.unresolved_extents,
                                                 UINT64_C(1))) {
          return false;
        }
        continue;
      }
      nalloc_large_head_snapshot snapshot;
      if (!nalloc_large_head_snapshot_read(head, &snapshot)) {
        return false;
      }
      if (available) {
        if (snapshot.state == NALLOC_LARGE_HEAD_UNINITIALIZED) {
          continue;
        }
        nalloc_large_head_physical physical;
        if (!nalloc_large_head_physical_read(head, snapshot, &physical)) {
          return false;
        }
        if (physical.committed_pages != 0U &&
            (!nalloc_statistics_add(&candidate.retained_extents, UINT64_C(1)) ||
             !nalloc_statistics_add(&candidate.retained_payload_pages,
                                    physical.committed_pages) ||
             !nalloc_statistics_add(&candidate.committed_payload_pages,
                                    physical.committed_pages))) {
          return false;
        }
        continue;
      }
      if (snapshot.state == NALLOC_LARGE_HEAD_PREPARED) {
        uint16_t cell_count = 0U;
        if (!nalloc_statistics_add_large_prepared(runtime, &group, extent,
                                                  anchor, head, snapshot,
                                                  &candidate, &cell_count)) {
          return false;
        }
        extent = (uint16_t)(extent + cell_count - UINT16_C(1));
      } else if (snapshot.state == NALLOC_LARGE_HEAD_QUARANTINED) {
        if (!nalloc_statistics_add(&candidate.quarantined_extents,
                                   UINT64_C(1))) {
          return false;
        }
      } else if (snapshot.state == NALLOC_LARGE_HEAD_UNINITIALIZED) {
        if (!nalloc_statistics_add(&candidate.unresolved_extents,
                                   UINT64_C(1))) {
          return false;
        }
      } else {
        return false;
      }
    }
  }
  *statistics = candidate;
  return true;
}
