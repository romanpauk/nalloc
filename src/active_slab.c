#include "nalloc/internal/active_slab.h"

static nalloc_slab_result
nalloc_active_slab_result(nalloc_slab_outcome outcome,
                          nalloc_vm_status operation_status) {
  return (nalloc_slab_result){outcome, operation_status};
}

bool nalloc_active_slab_table_initialize(nalloc_active_slab_table *table) {
  if (table == NULL) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    table->by_class[index] = nalloc_page_id_invalid();
    table->partial_hint[index] = nalloc_page_id_invalid();
  }
  table->rescan_class_mask = UINT64_C(0);
  return true;
}

bool nalloc_active_slab_table_is_canonical(
    const nalloc_active_slab_table *table,
    const nalloc_geometry_layout *layout) {
  if (table == NULL || layout == NULL || layout->geometry.page_count == 0U) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    const nalloc_page_id anchor = table->by_class[index];
    const nalloc_page_id hint = table->partial_hint[index];
    if ((nalloc_page_id_is_valid(anchor) &&
         anchor.value >= layout->geometry.page_count) ||
        (nalloc_page_id_is_valid(hint) &&
         hint.value >= layout->geometry.page_count) ||
        (nalloc_page_id_is_valid(anchor) &&
         nalloc_page_id_equal(anchor, hint))) {
      return false;
    }
  }
  return (table->rescan_class_mask & ~NALLOC_ACTIVE_SLAB_POLICY_MASK) == 0U;
}

static void
nalloc_active_slab_set_remote_cursor(nalloc_active_slab_table *table,
                                     uint16_t cursor) {
  table->rescan_class_mask =
      (table->rescan_class_mask & ~NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_MASK) |
      ((uint64_t)cursor << NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_SHIFT);
}

static bool nalloc_active_slab_cursor_for_page(const nalloc_page_arena *arena,
                                               nalloc_page_id page,
                                               uint16_t *cursor) {
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    if (page.value >= first && page.value - first < NALLOC_CHUNK_PAGES) {
      *cursor = (uint16_t)((uint16_t)entry * (uint16_t)NALLOC_CHUNK_PAGES +
                           (uint16_t)(page.value - first));
      return true;
    }
  }
  return false;
}

bool nalloc_active_slab_allocate_checked(const nalloc_active_slab_table *table,
                                         const nalloc_geometry_layout *layout,
                                         nalloc_owner_token owner,
                                         nalloc_class_id size_class,
                                         uintptr_t *address) {
  if (table == NULL || address == NULL ||
      nalloc_size_class_record_checked(size_class) == NULL) {
    return false;
  }
  const nalloc_page_id anchor = table->by_class[size_class.value];
  return nalloc_page_id_is_valid(anchor) &&
         nalloc_slab_allocate_local_checked(layout, owner, size_class, anchor,
                                            address);
}

bool nalloc_active_slab_return_local_checked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, uintptr_t address) {
  if (!nalloc_active_slab_table_is_canonical(table, layout)) {
    return false;
  }
  nalloc_slab_local_return returned;
  if (!nalloc_slab_return_local_routed_checked(layout, owner, address,
                                               &returned)) {
    return false;
  }
  nalloc_active_slab_note_return_unchecked(table, returned.size_class,
                                           returned.anchor, returned.was_full);
  return true;
}

static nalloc_active_slab_candidates nalloc_active_slab_no_candidates(void) {
  return (nalloc_active_slab_candidates){
      .dense = nalloc_page_id_invalid(),
      .empty = nalloc_page_id_invalid(),
      .sparse = nalloc_page_id_invalid(),
      .dense_available = UINT16_MAX,
      .sparse_available = UINT16_MAX,
      .dense_count = 0U,
      .empty_count = 0U,
      .sparse_count = 0U,
      .reserved = 0U,
  };
}

static void
nalloc_active_slab_consider(nalloc_active_slab_candidates *candidates,
                            nalloc_page_id anchor, uint16_t available,
                            nalloc_slab_density_category category) {
  if (category == NALLOC_SLAB_DENSITY_DENSE &&
      available < candidates->dense_available) {
    candidates->dense = anchor;
    candidates->dense_available = available;
  } else if (category == NALLOC_SLAB_DENSITY_SPARSE &&
             available < candidates->sparse_available) {
    candidates->sparse = anchor;
    candidates->sparse_available = available;
  } else if (category == NALLOC_SLAB_DENSITY_EMPTY &&
             !nalloc_page_id_is_valid(candidates->empty)) {
    candidates->empty = anchor;
  }
  if (category == NALLOC_SLAB_DENSITY_DENSE) {
    ++candidates->dense_count;
  } else if (category == NALLOC_SLAB_DENSITY_SPARSE) {
    ++candidates->sparse_count;
  } else if (category == NALLOC_SLAB_DENSITY_EMPTY) {
    ++candidates->empty_count;
  }
}

bool nalloc_active_slab_candidates_scan(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id excluded,
    const nalloc_slab_density_policy *policy,
    nalloc_active_slab_candidates *candidates) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_record_checked(size_class);
  if (candidates == NULL || size_record == NULL ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_slab_density_policy_is_canonical(
          policy, nalloc_size_class_slot_count(size_record))) {
    return false;
  }

  nalloc_active_slab_candidates candidate = nalloc_active_slab_no_candidates();
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t remaining = layout->geometry.page_count - first;
    const uint16_t page_count = remaining < NALLOC_CHUNK_PAGES
                                    ? (uint16_t)remaining
                                    : (uint16_t)NALLOC_CHUNK_PAGES;
    for (uint16_t local = 0U; local < page_count; ++local) {
      const nalloc_page_id page = nalloc_page_id_make(first + local);
      if (nalloc_page_id_equal(page, excluded)) {
        continue;
      }
      uint16_t available = 0U;
      const nalloc_slab_probe_outcome probed = nalloc_slab_local_probe_checked(
          layout, arena->owner, size_class, page, &available);
      if (probed == NALLOC_SLAB_PROBE_INVALID) {
        return false;
      }
      if (probed != NALLOC_SLAB_PROBE_READY) {
        continue;
      }
      const nalloc_slab_density_category category =
          nalloc_slab_density_classify(
              policy, nalloc_size_class_slot_count(size_record), available);
      if (category == NALLOC_SLAB_DENSITY_INVALID) {
        return false;
      }
      nalloc_active_slab_consider(&candidate, page, available, category);
    }
  }
  *candidates = candidate;
  return true;
}

bool nalloc_active_slab_poll_remote(nalloc_active_slab_table *table,
                                    const nalloc_page_arena *arena,
                                    const nalloc_geometry_layout *layout,
                                    uint16_t page_budget) {
  if (table == NULL || page_budget == 0U ||
      page_budget > NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_CAPACITY ||
      !nalloc_active_slab_table_is_canonical(table, layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout)) {
    return false;
  }
  if (arena->chunk_count == 0U) {
    return true;
  }

  const uint16_t span =
      (uint16_t)((uint16_t)arena->chunk_count * (uint16_t)NALLOC_CHUNK_PAGES);
  uint16_t cursor = nalloc_active_slab_remote_cursor(table);
  if (cursor >= span) {
    cursor = 0U;
  }
  for (uint16_t visited = 0U; visited < page_budget; ++visited) {
    const uint8_t entry = (uint8_t)(cursor >> NALLOC_CHUNK_PAGE_SHIFT);
    const uint16_t local = (uint16_t)(cursor & (NALLOC_CHUNK_PAGES - 1U));
    ++cursor;
    if (cursor == span) {
      cursor = 0U;
    }
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    if (first + local >= layout->geometry.page_count) {
      continue;
    }
    nalloc_slab_snapshot snapshot;
    const nalloc_slab_probe_outcome outcome = nalloc_slab_snapshot_checked(
        layout, arena->owner, nalloc_page_id_make(first + local), &snapshot);
    if (outcome == NALLOC_SLAB_PROBE_INVALID) {
      return false;
    }
    if (outcome != NALLOC_SLAB_PROBE_READY || snapshot.remote_pending == 0U) {
      continue;
    }
    nalloc_bitmap_drain_result drained;
    if (!nalloc_slab_drain_remote_checked(layout, arena->owner,
                                          snapshot.size_class, snapshot.anchor,
                                          &drained) ||
        drained.overlap_with_local) {
      return false;
    }
    if (drained.returned_count != 0U) {
      nalloc_active_slab_note_return_unchecked(table, snapshot.size_class,
                                               snapshot.anchor,
                                               snapshot.available == 0U);
    }
  }
  nalloc_active_slab_set_remote_cursor(table, cursor);
  return true;
}

static nalloc_slab_result nalloc_active_slab_abort_created(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor) {
  (void)nalloc_slab_retire_empty(arena, layout, size_class, anchor);
  return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
}

static nalloc_slab_result nalloc_active_slab_select(
    nalloc_active_slab_table *table, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id anchor, uintptr_t *address) {
  const nalloc_page_id prior = table->by_class[size_class.value];
  uint16_t prior_cursor = 0U;
  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_active_slab_cursor_for_page(arena, prior, &prior_cursor)) {
    return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
  }
  uintptr_t candidate = 0U;
  if (!nalloc_slab_allocate_local_unchecked(layout, size_class, anchor,
                                            &candidate)) {
    return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
  }
  table->by_class[size_class.value] = anchor;
  if (nalloc_page_id_is_valid(prior)) {
    nalloc_active_slab_set_remote_cursor(table, prior_cursor);
  }
  *address = candidate;
  return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
}

static uint16_t nalloc_active_slab_candidate_count(
    const nalloc_active_slab_candidates *candidates) {
  return (uint16_t)(candidates->dense_count + candidates->empty_count +
                    candidates->sparse_count);
}

nalloc_slab_result nalloc_active_slab_allocate_slow(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_slab_density_policy *policy, uintptr_t *address) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_record_checked(size_class);
  if (table == NULL || arena == NULL || address == NULL ||
      size_record == NULL ||
      !nalloc_active_slab_table_is_canonical(table, layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_slab_density_policy_is_canonical(
          policy, nalloc_size_class_slot_count(size_record))) {
    return nalloc_active_slab_result(NALLOC_SLAB_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT);
  }

  const nalloc_page_id prior = table->by_class[size_class.value];
  const uint64_t class_bit = UINT64_C(1) << size_class.value;
  if (nalloc_page_id_is_valid(prior)) {
    uint16_t available = 0U;
    if (!nalloc_slab_local_available_checked(layout, arena->owner, size_class,
                                             prior, &available)) {
      return nalloc_active_slab_result(NALLOC_SLAB_INVALID, NALLOC_VM_OK);
    }
    if (available != 0U) {
      uintptr_t candidate = 0U;
      if (!nalloc_slab_allocate_local_unchecked(layout, size_class, prior,
                                                &candidate)) {
        return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
      }
      *address = candidate;
      return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
    }
    nalloc_bitmap_drain_result drained;
    if (!nalloc_slab_drain_remote_checked(layout, arena->owner, size_class,
                                          prior, &drained) ||
        drained.overlap_with_local) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
    if (drained.returned_count != 0U) {
      uintptr_t candidate = 0U;
      if (!nalloc_slab_allocate_local_unchecked(layout, size_class, prior,
                                                &candidate)) {
        return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
      }
      *address = candidate;
      return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
    }
  }

  if (!nalloc_active_slab_poll_remote(table, arena, layout,
                                      size_record->slab_pages)) {
    return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
  }
  if (nalloc_page_id_is_valid(prior)) {
    uintptr_t candidate = 0U;
    if (nalloc_slab_allocate_local_unchecked(layout, size_class, prior,
                                             &candidate)) {
      *address = candidate;
      return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
    }
  }

  nalloc_active_slab_candidates candidates = nalloc_active_slab_no_candidates();
  const nalloc_page_id hint = table->partial_hint[size_class.value];
  if (nalloc_page_id_is_valid(hint)) {
    uint16_t available = 0U;
    if (nalloc_slab_local_probe_checked(layout, arena->owner, size_class, hint,
                                        &available) !=
        NALLOC_SLAB_PROBE_READY) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
    const nalloc_slab_density_category category = nalloc_slab_density_classify(
        policy, nalloc_size_class_slot_count(size_record), available);
    if (category == NALLOC_SLAB_DENSITY_DENSE ||
        (category == NALLOC_SLAB_DENSITY_EMPTY &&
         (table->rescan_class_mask & class_bit) == 0U)) {
      const nalloc_slab_result selected = nalloc_active_slab_select(
          table, arena, layout, size_class, hint, address);
      if (selected.outcome == NALLOC_SLAB_OK) {
        table->partial_hint[size_class.value] = nalloc_page_id_invalid();
      }
      return selected;
    }
    if (category != NALLOC_SLAB_DENSITY_SPARSE &&
        category != NALLOC_SLAB_DENSITY_EMPTY) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
    if (category == NALLOC_SLAB_DENSITY_SPARSE) {
      candidates.sparse = hint;
      candidates.sparse_available = available;
      candidates.sparse_count = 1U;
    }
  }

  if ((table->rescan_class_mask & class_bit) != 0U) {
    if (!nalloc_active_slab_candidates_scan(arena, layout, size_class, prior,
                                            policy, &candidates)) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
    const uint16_t candidate_count =
        nalloc_active_slab_candidate_count(&candidates);
    const nalloc_page_id selected = nalloc_page_id_is_valid(candidates.dense)
                                        ? candidates.dense
                                        : candidates.empty;
    if (nalloc_page_id_is_valid(selected)) {
      const nalloc_slab_result result = nalloc_active_slab_select(
          table, arena, layout, size_class, selected, address);
      if (result.outcome == NALLOC_SLAB_OK) {
        table->partial_hint[size_class.value] = nalloc_page_id_invalid();
        if (candidate_count > 1U) {
          table->rescan_class_mask |= class_bit;
        } else {
          table->rescan_class_mask &= ~class_bit;
        }
      }
      return result;
    }
    table->partial_hint[size_class.value] = candidates.sparse;
    if (candidates.sparse_count > 1U) {
      table->rescan_class_mask |= class_bit;
    } else {
      table->rescan_class_mask &= ~class_bit;
    }
  }

  nalloc_page_id replacement = nalloc_page_id_invalid();
  const nalloc_slab_result created = nalloc_slab_create(
      arena, layout, backend, size_class, start_entry, &replacement);
  if (created.outcome != NALLOC_SLAB_OK) {
    if (created.outcome == NALLOC_SLAB_NO_CAPACITY &&
        policy->allow_sparse_fallback &&
        nalloc_page_id_is_valid(candidates.sparse)) {
      const nalloc_slab_result selected = nalloc_active_slab_select(
          table, arena, layout, size_class, candidates.sparse, address);
      if (selected.outcome == NALLOC_SLAB_OK &&
          nalloc_page_id_equal(table->partial_hint[size_class.value],
                               candidates.sparse)) {
        table->partial_hint[size_class.value] = nalloc_page_id_invalid();
      }
      return selected;
    }
    return created;
  }
  uint16_t prior_cursor = 0U;
  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_active_slab_cursor_for_page(arena, prior, &prior_cursor)) {
    return nalloc_active_slab_abort_created(arena, layout, size_class,
                                            replacement);
  }
  uintptr_t candidate = 0U;
  if (!nalloc_slab_allocate_local_unchecked(layout, size_class, replacement,
                                            &candidate)) {
    return nalloc_active_slab_abort_created(arena, layout, size_class,
                                            replacement);
  }
  table->by_class[size_class.value] = replacement;
  if (nalloc_page_id_is_valid(prior)) {
    nalloc_active_slab_set_remote_cursor(table, prior_cursor);
  }
  *address = candidate;
  return created;
}

bool nalloc_active_slab_retire_known_empty(nalloc_active_slab_table *table,
                                           nalloc_page_arena *arena,
                                           const nalloc_geometry_layout *layout,
                                           nalloc_class_id size_class,
                                           nalloc_page_id anchor) {
  if (table == NULL || arena == NULL ||
      nalloc_size_class_record_checked(size_class) == NULL ||
      !nalloc_page_id_is_valid(anchor) ||
      !nalloc_active_slab_table_is_canonical(table, layout)) {
    return false;
  }
  if (!nalloc_slab_retire_empty(arena, layout, size_class, anchor)) {
    return false;
  }
  nalloc_active_slab_forget_unchecked(table, size_class, anchor);
  return true;
}

bool nalloc_active_slab_retire_empty(nalloc_active_slab_table *table,
                                     nalloc_page_arena *arena,
                                     const nalloc_geometry_layout *layout,
                                     nalloc_class_id size_class) {
  if (table == NULL || size_class.value >= NALLOC_SIZE_CLASS_COUNT) {
    return false;
  }
  return nalloc_active_slab_retire_known_empty(
      table, arena, layout, size_class, table->by_class[size_class.value]);
}
