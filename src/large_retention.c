#include "nalloc/internal/large_retention.h"

#include "nalloc/internal/large_plane.h"

static nalloc_large_retention_report
nalloc_large_retention_invalid_report(void) {
  return (nalloc_large_retention_report){
      .outcome = NALLOC_RETENTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

bool nalloc_large_retention_policy_is_canonical(
    const nalloc_large_retention_policy *policy) {
  return policy != NULL && policy->page_goal != 0U &&
         policy->page_goal <= NALLOC_LARGE_RETENTION_PAGE_CAPACITY &&
         policy->scan_limit != 0U && policy->reclaim_limit != 0U &&
         policy->reserved == 0U;
}

static bool nalloc_large_retention_group_extent_count(
    const nalloc_large_pool_components *pool, uint16_t global_group,
    uint16_t *extent_count) {
  if (pool == NULL || extent_count == NULL ||
      global_group >= pool->group_count) {
    return false;
  }
  const uint16_t count = pool->groups[global_group].extent_count;
  if (count == 0U || count > NALLOC_LARGE_ZONE_GROUP_CAPACITY) {
    return false;
  }
  *extent_count = count;
  return true;
}

bool nalloc_large_retention_cursor_initialize(
    const nalloc_large_runtime *runtime,
    nalloc_large_retention_cursor *cursor) {
  nalloc_large_pool_components pool;
  uint16_t extent_count = 0U;
  if (cursor == NULL || !nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_large_pool_resolve(runtime->pool, &pool) ||
      pool.group_count == 0U ||
      !nalloc_large_retention_group_extent_count(
          &pool, (uint16_t)(pool.group_count - UINT16_C(1)), &extent_count)) {
    return false;
  }
  *cursor = (nalloc_large_retention_cursor){
      .global_group = (uint16_t)(pool.group_count - UINT16_C(1)),
      .extent = (uint16_t)(extent_count - UINT16_C(1)),
  };
  return true;
}

static bool nalloc_large_retention_cursor_resolve(
    const nalloc_large_runtime *runtime,
    const nalloc_large_retention_cursor *cursor,
    nalloc_large_pool_components *pool, uint16_t *extent_count) {
  return cursor != NULL && pool != NULL && extent_count != NULL &&
         nalloc_large_runtime_is_canonical(runtime) &&
         nalloc_large_pool_resolve(runtime->pool, pool) &&
         cursor->global_group < pool->group_count &&
         nalloc_large_retention_group_extent_count(pool, cursor->global_group,
                                                   extent_count) &&
         cursor->extent < *extent_count;
}

bool nalloc_large_retention_cursor_is_canonical(
    const nalloc_large_runtime *runtime,
    const nalloc_large_retention_cursor *cursor) {
  nalloc_large_pool_components pool;
  uint16_t extent_count = 0U;
  return nalloc_large_retention_cursor_resolve(runtime, cursor, &pool,
                                               &extent_count);
}

static bool
nalloc_large_retention_retreat(const nalloc_large_pool_components *pool,
                               uint16_t last_group,
                               nalloc_large_retention_cursor *cursor) {
  if (cursor->extent != 0U) {
    --cursor->extent;
    return true;
  }
  cursor->global_group = cursor->global_group == 0U
                             ? last_group
                             : (uint16_t)(cursor->global_group - UINT16_C(1));
  uint16_t extent_count = 0U;
  if (!nalloc_large_retention_group_extent_count(pool, cursor->global_group,
                                                 &extent_count)) {
    return false;
  }
  cursor->extent = (uint16_t)(extent_count - UINT16_C(1));
  return true;
}

static bool
nalloc_large_retention_last_group(const nalloc_large_pool_components *pool,
                                  uint32_t page_limit, uint16_t *last_group,
                                  bool *has_extent) {
  if (pool == NULL || last_group == NULL || has_extent == NULL) {
    return false;
  }
  if (page_limit < nalloc_large_zone_records[0].usable_pages) {
    *last_group = 0U;
    *has_extent = false;
    return true;
  }
  uint8_t zone_value = (uint8_t)(NALLOC_LARGE_ZONE_COUNT - UINT8_C(1));
  if (page_limit < nalloc_large_zone_records[zone_value].usable_pages) {
    /* The branch caps this product below 1 GiB on 32- and 64-bit size_t. */
    const size_t bytes = (size_t)page_limit * NALLOC_LARGE_ZONE_PAGE_BYTES;
    zone_value = nalloc_large_zone_map_size(bytes).value;
    if (nalloc_large_zone_records[zone_value].usable_pages > page_limit) {
      --zone_value;
    }
  }
  const nalloc_large_pool_zone_record span = pool->directory->zones[zone_value];
  if (span.group_count == 0U || span.first_group >= pool->group_count ||
      span.group_count > pool->group_count - span.first_group) {
    return false;
  }
  *last_group = (uint16_t)(span.first_group + span.group_count - UINT16_C(1));
  *has_extent = true;
  return true;
}

static bool
nalloc_large_retention_anchor(const nalloc_geometry_layout *layout,
                              const nalloc_large_zone_snapshot *group,
                              uint16_t extent, nalloc_page_id *anchor) {
  const uint64_t chunk = (uint64_t)group->first_chunk.value +
                         (uint64_t)extent * group->stride_chunks;
  const uint64_t page = chunk << NALLOC_CHUNK_PAGE_SHIFT;
  if (layout == NULL || anchor == NULL || extent >= group->extent_count ||
      page > UINT32_MAX || page >= layout->geometry.page_count) {
    return false;
  }
  *anchor = nalloc_page_id_make((uint32_t)page);
  return true;
}

static bool
nalloc_large_retention_extent_available(const nalloc_large_zone_snapshot *group,
                                        uint16_t extent) {
  return (group->available_words[extent / UINT16_C(64)] &
          (UINT64_C(1) << (extent % UINT16_C(64)))) != 0U;
}

static bool
nalloc_large_retention_cursor_equal(nalloc_large_retention_cursor left,
                                    nalloc_large_retention_cursor right) {
  return left.global_group == right.global_group && left.extent == right.extent;
}

static bool nalloc_large_retention_add_pages(
    nalloc_large_retention_observation *observation, uint32_t pages,
    bool protected_pages) {
  if (pages >
      NALLOC_LARGE_RETENTION_PAGE_CAPACITY - observation->retained_pages) {
    return false;
  }
  observation->retained_pages += pages;
  if (protected_pages) {
    observation->protected_pages += pages;
  }
  return true;
}

bool nalloc_large_retention_observe(
    const nalloc_large_runtime *runtime,
    nalloc_large_retention_observation *observation) {
  nalloc_large_pool_components pool;
  if (observation == NULL || !nalloc_large_runtime_is_canonical(runtime) ||
      !nalloc_large_pool_resolve(runtime->pool, &pool)) {
    return false;
  }

  nalloc_large_retention_observation observed = {0U, 0U};
  for (uint16_t global_group = 0U; global_group < pool.group_count;
       ++global_group) {
    nalloc_large_zone_snapshot group;
    if (!nalloc_large_zone_group_snapshot_read(&pool.groups[global_group],
                                               &group)) {
      return false;
    }
    if (group.searched == 0U) {
      continue;
    }
    const nalloc_large_zone_record *const zone_record =
        nalloc_large_zone_try_record(group.zone);
    if (zone_record == NULL) {
      return false;
    }
    for (uint16_t extent = 0U; extent < group.extent_count; ++extent) {
      nalloc_page_id anchor = nalloc_page_id_invalid();
      nalloc_large_head_record *head = NULL;
      if (!nalloc_large_retention_anchor(runtime->layout, &group, extent,
                                         &anchor)) {
        return false;
      }
      /* An unresolved record belongs to an untouched metadata page, or to a
       * concurrent metadata-page publication. It cannot yet describe a stable
       * empty retained extent and must not be faulted in by observation. */
      if (!nalloc_large_plane_resolve(runtime->layout, anchor, &head)) {
        continue;
      }
      nalloc_large_head_snapshot snapshot;
      if (!nalloc_large_head_snapshot_read(head, &snapshot)) {
        if (!nalloc_large_retention_add_pages(
                &observed, zone_record->usable_pages, true)) {
          return false;
        }
        continue;
      }
      const uint32_t committed_pages =
          nalloc_large_head_snapshot_committed_pages(snapshot);
      switch (snapshot.state) {
      case NALLOC_LARGE_HEAD_AVAILABLE:
        if (!nalloc_large_retention_add_pages(
                &observed, committed_pages,
                !nalloc_large_retention_extent_available(&group, extent))) {
          return false;
        }
        break;
      case NALLOC_LARGE_HEAD_INITIALIZING:
      case NALLOC_LARGE_HEAD_RETIRING:
      case NALLOC_LARGE_HEAD_QUARANTINED:
        if (!nalloc_large_retention_add_pages(&observed, committed_pages,
                                              true)) {
          return false;
        }
        break;
      default:
        break;
      }
    }
  }
  *observation = observed;
  return true;
}

nalloc_large_retention_report
nalloc_large_retention_reclaim(const nalloc_large_runtime *runtime,
                               const nalloc_large_retention_policy *policy,
                               nalloc_large_retention_cursor *cursor) {
  nalloc_large_pool_components pool;
  uint16_t extent_count = 0U;
  if (!nalloc_large_retention_policy_is_canonical(policy) ||
      !nalloc_large_retention_cursor_resolve(runtime, cursor, &pool,
                                             &extent_count)) {
    return nalloc_large_retention_invalid_report();
  }

  uint16_t last_group = 0U;
  bool has_extent = false;
  if (!nalloc_large_retention_last_group(&pool, policy->page_goal, &last_group,
                                         &has_extent)) {
    return nalloc_large_retention_invalid_report();
  }
  if (!has_extent) {
    return (nalloc_large_retention_report){
        .outcome = NALLOC_RETENTION_NO_WORK,
        .operation_status = NALLOC_VM_OK,
    };
  }
  if (cursor->global_group > last_group) {
    if (!nalloc_large_retention_group_extent_count(&pool, last_group,
                                                   &extent_count)) {
      return nalloc_large_retention_invalid_report();
    }
    *cursor = (nalloc_large_retention_cursor){
        .global_group = last_group,
        .extent = (uint16_t)(extent_count - UINT16_C(1)),
    };
  }

  const nalloc_large_retention_cursor scan_start = *cursor;
  nalloc_large_retention_report report = {
      .outcome = NALLOC_RETENTION_PARTIAL,
      .operation_status = NALLOC_VM_OK,
  };
  bool complete_scan = false;
  uint16_t snapshotted_group = UINT16_MAX;
  nalloc_large_zone_snapshot group = {0};
  while (report.scanned_extents < policy->scan_limit &&
         report.reclaim_calls < policy->reclaim_limit &&
         report.reclaimed_pages < policy->page_goal && !complete_scan) {
    if (snapshotted_group != cursor->global_group) {
      if (!nalloc_large_zone_group_snapshot_read(
              &pool.groups[cursor->global_group], &group) ||
          cursor->extent >= group.extent_count) {
        report.outcome = NALLOC_RETENTION_INVALID;
        report.operation_status = NALLOC_VM_INVALID_ARGUMENT;
        return report;
      }
      snapshotted_group = cursor->global_group;
    }

    const uint16_t extent = cursor->extent;
    nalloc_page_id anchor = nalloc_page_id_invalid();
    if (!nalloc_large_retention_anchor(runtime->layout, &group, extent,
                                       &anchor) ||
        !nalloc_large_retention_retreat(&pool, last_group, cursor)) {
      report.outcome = NALLOC_RETENTION_INVALID;
      report.operation_status = NALLOC_VM_INVALID_ARGUMENT;
      return report;
    }
    ++report.scanned_extents;
    complete_scan = nalloc_large_retention_cursor_equal(*cursor, scan_start);

    nalloc_large_head_record *head = NULL;
    nalloc_large_head_snapshot head_snapshot;
    if (!nalloc_large_retention_extent_available(&group, extent) ||
        !nalloc_large_plane_resolve(runtime->layout, anchor, &head) ||
        !nalloc_large_head_snapshot_read(head, &head_snapshot) ||
        head_snapshot.state != NALLOC_LARGE_HEAD_AVAILABLE) {
      continue;
    }

    ++report.reclaim_calls;
    uint32_t reclaimed_pages = 0U;
    const uint32_t page_limit = policy->page_goal - report.reclaimed_pages;
    const nalloc_large_result reclaimed = nalloc_large_reclaim_extent(
        runtime, anchor, page_limit, &reclaimed_pages);
    if (reclaimed.outcome == NALLOC_LARGE_OK) {
      if (reclaimed_pages == 0U || reclaimed_pages > page_limit) {
        report.outcome = NALLOC_RETENTION_INVALID;
        report.operation_status = NALLOC_VM_INVALID_ARGUMENT;
        return report;
      }
      report.reclaimed_pages += reclaimed_pages;
      ++report.reclaimed_extents;
      continue;
    }
    if (reclaimed.outcome == NALLOC_LARGE_UNAVAILABLE ||
        reclaimed.outcome == NALLOC_LARGE_RETRYABLE) {
      continue;
    }
    report.outcome = reclaimed.outcome == NALLOC_LARGE_QUARANTINED
                         ? NALLOC_RETENTION_QUARANTINED
                         : NALLOC_RETENTION_INVALID;
    report.operation_status = reclaimed.operation_status;
    return report;
  }

  if (report.reclaimed_pages == policy->page_goal) {
    report.outcome = NALLOC_RETENTION_OK;
  } else if (complete_scan && report.reclaimed_pages == 0U) {
    report.outcome = NALLOC_RETENTION_NO_WORK;
  }
  return report;
}
