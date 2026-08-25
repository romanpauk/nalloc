#include "nalloc/internal/allocation_statistics.h"

#include <limits.h>

#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/large_plane.h"
#include "nalloc/internal/run_plane.h"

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

static bool nalloc_statistics_add_medium(
    const nalloc_allocation_runtime *runtime, const nalloc_owner_domain *owner,
    nalloc_page_id anchor, nalloc_page_descriptor descriptor,
    const nalloc_chunk_page_bitmap *bitmap,
    const nalloc_page_descriptor *descriptors, uint16_t local,
    nalloc_allocation_owner_statistics *statistics, uint16_t *page_count) {
  const uint32_t count = nalloc_page_descriptor_span_page_count(descriptor);
  nalloc_run_head_record *head = NULL;
  nalloc_run_head_snapshot snapshot;
  nalloc_run_head_fields fields;
  size_t usable_bytes = 0U;
  if (count < NALLOC_RUN_HEAD_MIN_PAGES || count > NALLOC_CHUNK_PAGES ||
      nalloc_page_descriptor_span_anchor(descriptor).value != anchor.value ||
      !nalloc_statistics_span_matches(bitmap, descriptors, local,
                                      (uint16_t)count, descriptor) ||
      !nalloc_run_plane_resolve((void *)runtime->small->layout, anchor,
                                &head) ||
      !nalloc_run_head_snapshot_read(head, &snapshot) ||
      !nalloc_owner_token_equal(snapshot.owner, owner->arena.owner) ||
      (snapshot.state != NALLOC_RUN_HEAD_LIVE &&
       snapshot.state != NALLOC_RUN_HEAD_RETURNED) ||
      !nalloc_run_head_fields_read(
          head, (nalloc_run_head_stamp){snapshot.owner, snapshot.generation},
          snapshot.state, &fields) ||
      fields.page_count != count || fields.returned_offset != 0U ||
      fields.alignment_shift != runtime->small->layout->geometry.page_shift ||
      fields.flags != nalloc_page_descriptor_span_flags(descriptor) ||
      (fields.flags & NALLOC_RUN_HEAD_FLAG_COMMITTED) == 0U ||
      !nalloc_size_multiply_checked(
          (size_t)count, runtime->small->layout->page_size, &usable_bytes) ||
      (size_t)fields.usable_size > usable_bytes ||
      !nalloc_statistics_add(&statistics->described_payload_pages, count) ||
      !nalloc_statistics_add(&statistics->committed_payload_pages, count)) {
    return false;
  }
  if (snapshot.state == NALLOC_RUN_HEAD_LIVE) {
    if (!nalloc_statistics_add(&statistics->medium_live_runs, UINT64_C(1)) ||
        !nalloc_statistics_add(&statistics->medium_live_requested_bytes,
                               fields.usable_size) ||
        !nalloc_statistics_add(&statistics->medium_live_usable_bytes,
                               (uint64_t)usable_bytes)) {
      return false;
    }
  } else if (!nalloc_statistics_add(&statistics->medium_remote_pending_runs,
                                    UINT64_C(1))) {
    return false;
  }
  *page_count = (uint16_t)count;
  return true;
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
        kind == NALLOC_PAGE_KIND_SLAB
            ? nalloc_statistics_add_slab(runtime, owner, page, descriptor,
                                         bitmap, descriptors, local, statistics,
                                         &span_pages)
        : kind == NALLOC_PAGE_KIND_PAGE_RUN
            ? nalloc_statistics_add_medium(runtime, owner, page, descriptor,
                                           bitmap, descriptors, local,
                                           statistics, &span_pages)
            : false;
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
      if (!nalloc_statistics_add_described_chunk(
              runtime, owner, bitmap, owner->arena.entries[entry].chunk,
              &candidate)) {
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

static bool nalloc_statistics_add_large_live(
    const nalloc_allocation_runtime *runtime, nalloc_page_id anchor,
    nalloc_large_zone_id zone, const nalloc_large_head_record *head,
    nalloc_large_head_snapshot snapshot,
    nalloc_allocation_large_statistics *statistics) {
  nalloc_large_head_fields fields;
  uintptr_t address = 0U;
  size_t usable_bytes = 0U;
  if (!nalloc_large_head_fields_read(head, snapshot, &fields) ||
      fields.zone.value != zone.value ||
      !nalloc_geometry_page_address_checked(&runtime->small->layout->geometry,
                                            anchor, &address) ||
      !nalloc_large_usable_size(runtime->large, address, &usable_bytes) ||
      !nalloc_statistics_add(&statistics->live_extents, UINT64_C(1)) ||
      !nalloc_statistics_add(&statistics->live_requested_bytes,
                             fields.requested_size) ||
      !nalloc_statistics_add(&statistics->live_usable_bytes,
                             (uint64_t)usable_bytes) ||
      !nalloc_statistics_add(
          &statistics->described_payload_pages,
          (uint64_t)(usable_bytes / runtime->small->layout->page_size)) ||
      !nalloc_statistics_add(&statistics->committed_payload_pages,
                             fields.committed_pages)) {
    return false;
  }
  return true;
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
      if (snapshot.state == NALLOC_LARGE_HEAD_LIVE) {
        if (!nalloc_statistics_add_large_live(runtime, anchor, group.zone, head,
                                              snapshot, &candidate)) {
          return false;
        }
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
