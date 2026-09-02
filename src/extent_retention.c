#include "nalloc/internal/extent_retention.h"

#include "nalloc/internal/extent_plane.h"

static nalloc_extent_retention_report
nalloc_extent_retention_invalid_report(void) {
  return (nalloc_extent_retention_report){
      .outcome = NALLOC_RETENTION_INVALID,
      .operation_status = NALLOC_VM_INVALID_ARGUMENT,
  };
}

bool nalloc_extent_retention_policy_is_canonical(
    const nalloc_extent_retention_policy *policy) {
  return policy != NULL && policy->page_goal != 0U &&
         policy->page_goal <= NALLOC_EXTENT_RETENTION_PAGE_CAPACITY &&
         policy->scan_limit != 0U && policy->reclaim_limit != 0U &&
         policy->reserved == 0U;
}

static bool nalloc_extent_retention_group_extent_count(
    const nalloc_extent_pool_components *pool, uint16_t global_group,
    uint16_t *extent_count) {
  if (pool == NULL || extent_count == NULL ||
      global_group >= pool->group_count) {
    return false;
  }
  const uint16_t count = pool->groups[global_group].extent_count;
  if (count == 0U || count > NALLOC_EXTENT_CLASS_GROUP_CAPACITY) {
    return false;
  }
  *extent_count = count;
  return true;
}

bool nalloc_extent_retention_cursor_initialize(
    const nalloc_page_slot_runtime *runtime,
    nalloc_extent_retention_cursor *cursor) {
  nalloc_extent_pool_components pool;
  uint16_t extent_count = 0U;
  if (cursor == NULL || !nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_extent_pool_resolve(runtime->pool, &pool) ||
      pool.group_count == 0U ||
      !nalloc_extent_retention_group_extent_count(
          &pool, (uint16_t)(pool.group_count - UINT16_C(1)), &extent_count)) {
    return false;
  }
  *cursor = (nalloc_extent_retention_cursor){
      .global_group = (uint16_t)(pool.group_count - UINT16_C(1)),
      .extent = (uint16_t)(extent_count - UINT16_C(1)),
  };
  return true;
}

static bool nalloc_extent_retention_cursor_resolve(
    const nalloc_page_slot_runtime *runtime,
    const nalloc_extent_retention_cursor *cursor,
    nalloc_extent_pool_components *pool, uint16_t *extent_count) {
  return cursor != NULL && pool != NULL && extent_count != NULL &&
         nalloc_page_slot_runtime_is_canonical(runtime) &&
         nalloc_extent_pool_resolve(runtime->pool, pool) &&
         cursor->global_group < pool->group_count &&
         nalloc_extent_retention_group_extent_count(pool, cursor->global_group,
                                                    extent_count) &&
         cursor->extent < *extent_count;
}

bool nalloc_extent_retention_cursor_is_canonical(
    const nalloc_page_slot_runtime *runtime,
    const nalloc_extent_retention_cursor *cursor) {
  nalloc_extent_pool_components pool;
  uint16_t extent_count = 0U;
  return nalloc_extent_retention_cursor_resolve(runtime, cursor, &pool,
                                                &extent_count);
}

static bool
nalloc_extent_retention_retreat(const nalloc_extent_pool_components *pool,
                                uint16_t last_group,
                                nalloc_extent_retention_cursor *cursor) {
  if (cursor->extent != 0U) {
    --cursor->extent;
    return true;
  }
  cursor->global_group = cursor->global_group == 0U
                             ? last_group
                             : (uint16_t)(cursor->global_group - UINT16_C(1));
  uint16_t extent_count = 0U;
  if (!nalloc_extent_retention_group_extent_count(pool, cursor->global_group,
                                                  &extent_count)) {
    return false;
  }
  cursor->extent = (uint16_t)(extent_count - UINT16_C(1));
  return true;
}

static bool
nalloc_extent_retention_last_group(const nalloc_extent_pool_components *pool,
                                   uint32_t page_limit, uint16_t *last_group,
                                   bool *has_extent) {
  if (pool == NULL || last_group == NULL || has_extent == NULL) {
    return false;
  }
  if (page_limit < nalloc_extent_class_records[0].usable_pages) {
    *last_group = 0U;
    *has_extent = false;
    return true;
  }
  uint8_t class_value = (uint8_t)(NALLOC_EXTENT_CLASS_COUNT - UINT8_C(1));
  if (page_limit < nalloc_extent_class_records[class_value].usable_pages) {
    /* The branch caps this product below 1 GiB on 32- and 64-bit size_t. */
    const size_t bytes = (size_t)page_limit * NALLOC_EXTENT_PAGE_BYTES;
    class_value = nalloc_extent_class_map_size(bytes).value;
    if (nalloc_extent_class_records[class_value].usable_pages > page_limit) {
      --class_value;
    }
  }
  const nalloc_extent_pool_class_record span =
      pool->directory->extent_classes[class_value];
  if (span.group_count == 0U || span.first_group >= pool->group_count ||
      span.group_count > pool->group_count - span.first_group) {
    return false;
  }
  *last_group = (uint16_t)(span.first_group + span.group_count - UINT16_C(1));
  *has_extent = true;
  return true;
}

static bool
nalloc_extent_retention_anchor(const nalloc_geometry_layout *layout,
                               const nalloc_extent_class_snapshot *group,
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

static bool nalloc_extent_retention_extent_available(
    const nalloc_extent_class_snapshot *group, uint16_t extent) {
  return (group->available_words[extent / UINT16_C(64)] &
          (UINT64_C(1) << (extent % UINT16_C(64)))) != 0U;
}

static bool
nalloc_extent_retention_cursor_equal(nalloc_extent_retention_cursor left,
                                     nalloc_extent_retention_cursor right) {
  return left.global_group == right.global_group && left.extent == right.extent;
}

static bool nalloc_extent_retention_add_pages(
    nalloc_extent_retention_observation *observation, uint32_t pages,
    bool protected_pages) {
  if (pages >
      NALLOC_EXTENT_RETENTION_PAGE_CAPACITY - observation->retained_pages) {
    return false;
  }
  observation->retained_pages += pages;
  if (protected_pages) {
    observation->protected_pages += pages;
  }
  return true;
}

bool nalloc_extent_retention_observe(
    const nalloc_page_slot_runtime *runtime,
    nalloc_extent_retention_observation *observation) {
  nalloc_extent_pool_components pool;
  if (observation == NULL || !nalloc_page_slot_runtime_is_canonical(runtime) ||
      !nalloc_extent_pool_resolve(runtime->pool, &pool)) {
    return false;
  }

  nalloc_extent_retention_observation observed = {0U, 0U};
  for (uint16_t global_group = 0U; global_group < pool.group_count;
       ++global_group) {
    nalloc_extent_class_snapshot group;
    if (!nalloc_extent_class_group_snapshot_read(&pool.groups[global_group],
                                                 &group)) {
      return false;
    }
    if (group.searched == 0U) {
      continue;
    }
    const nalloc_extent_class_record *const class_record =
        nalloc_extent_class_try_record(group.extent_class);
    if (class_record == NULL) {
      return false;
    }
    for (uint16_t extent = 0U; extent < group.extent_count; ++extent) {
      nalloc_page_id anchor = nalloc_page_id_invalid();
      nalloc_extent_head_record *head = NULL;
      if (!nalloc_extent_retention_anchor(runtime->layout, &group, extent,
                                          &anchor)) {
        return false;
      }
      /* An unresolved record belongs to an untouched metadata page, or to a
       * concurrent metadata-page publication. It cannot yet describe a stable
       * empty retained extent and must not be faulted in by observation. */
      if (!nalloc_extent_plane_resolve(runtime->layout, anchor, &head)) {
        continue;
      }
      nalloc_extent_head_snapshot snapshot;
      if (!nalloc_extent_head_snapshot_read(head, &snapshot)) {
        if (!nalloc_extent_retention_add_pages(
                &observed, class_record->usable_pages, true)) {
          return false;
        }
        continue;
      }
      const uint32_t committed_pages =
          nalloc_extent_head_snapshot_committed_pages(snapshot);
      switch (snapshot.state) {
      case NALLOC_EXTENT_HEAD_AVAILABLE:
        if (!nalloc_extent_retention_add_pages(
                &observed, committed_pages,
                !nalloc_extent_retention_extent_available(&group, extent))) {
          return false;
        }
        break;
      case NALLOC_EXTENT_HEAD_INITIALIZING:
      case NALLOC_EXTENT_HEAD_RETIRING:
      case NALLOC_EXTENT_HEAD_QUARANTINED:
        if (!nalloc_extent_retention_add_pages(&observed, committed_pages,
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

nalloc_extent_retention_report
nalloc_extent_retention_reclaim(const nalloc_page_slot_runtime *runtime,
                                const nalloc_extent_retention_policy *policy,
                                nalloc_extent_retention_cursor *cursor) {
  nalloc_extent_pool_components pool;
  uint16_t extent_count = 0U;
  if (!nalloc_extent_retention_policy_is_canonical(policy) ||
      !nalloc_extent_retention_cursor_resolve(runtime, cursor, &pool,
                                              &extent_count)) {
    return nalloc_extent_retention_invalid_report();
  }

  uint16_t last_group = 0U;
  bool has_extent = false;
  if (!nalloc_extent_retention_last_group(&pool, policy->page_goal, &last_group,
                                          &has_extent)) {
    return nalloc_extent_retention_invalid_report();
  }
  if (!has_extent) {
    return (nalloc_extent_retention_report){
        .outcome = NALLOC_RETENTION_NO_WORK,
        .operation_status = NALLOC_VM_OK,
    };
  }
  if (cursor->global_group > last_group) {
    if (!nalloc_extent_retention_group_extent_count(&pool, last_group,
                                                    &extent_count)) {
      return nalloc_extent_retention_invalid_report();
    }
    *cursor = (nalloc_extent_retention_cursor){
        .global_group = last_group,
        .extent = (uint16_t)(extent_count - UINT16_C(1)),
    };
  }

  const nalloc_extent_retention_cursor scan_start = *cursor;
  nalloc_extent_retention_report report = {
      .outcome = NALLOC_RETENTION_PARTIAL,
      .operation_status = NALLOC_VM_OK,
  };
  bool complete_scan = false;
  uint16_t snapshotted_group = UINT16_MAX;
  nalloc_extent_class_snapshot group = {0};
  while (report.scanned_extents < policy->scan_limit &&
         report.reclaim_calls < policy->reclaim_limit &&
         report.reclaimed_pages < policy->page_goal && !complete_scan) {
    if (snapshotted_group != cursor->global_group) {
      if (!nalloc_extent_class_group_snapshot_read(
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
    if (!nalloc_extent_retention_anchor(runtime->layout, &group, extent,
                                        &anchor) ||
        !nalloc_extent_retention_retreat(&pool, last_group, cursor)) {
      report.outcome = NALLOC_RETENTION_INVALID;
      report.operation_status = NALLOC_VM_INVALID_ARGUMENT;
      return report;
    }
    ++report.scanned_extents;
    complete_scan = nalloc_extent_retention_cursor_equal(*cursor, scan_start);

    nalloc_extent_head_record *head = NULL;
    nalloc_extent_head_snapshot head_snapshot;
    if (!nalloc_extent_retention_extent_available(&group, extent) ||
        !nalloc_extent_plane_resolve(runtime->layout, anchor, &head) ||
        !nalloc_extent_head_snapshot_read(head, &head_snapshot) ||
        head_snapshot.state != NALLOC_EXTENT_HEAD_AVAILABLE) {
      continue;
    }

    ++report.reclaim_calls;
    uint32_t reclaimed_pages = 0U;
    const uint32_t page_limit = policy->page_goal - report.reclaimed_pages;
    const nalloc_page_slot_status reclaimed = nalloc_page_slot_reclaim_extent(
        runtime, anchor, page_limit, &reclaimed_pages);
    if (reclaimed.outcome == NALLOC_PAGE_SLOT_OK) {
      if (reclaimed_pages == 0U || reclaimed_pages > page_limit) {
        report.outcome = NALLOC_RETENTION_INVALID;
        report.operation_status = NALLOC_VM_INVALID_ARGUMENT;
        return report;
      }
      report.reclaimed_pages += reclaimed_pages;
      ++report.reclaimed_extents;
      continue;
    }
    if (reclaimed.outcome == NALLOC_PAGE_SLOT_UNAVAILABLE ||
        reclaimed.outcome == NALLOC_PAGE_SLOT_RETRYABLE) {
      continue;
    }
    report.outcome = reclaimed.outcome == NALLOC_PAGE_SLOT_QUARANTINED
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
