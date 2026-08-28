#include "nalloc/internal/medium_runtime.h"

#include <limits.h>

#include "nalloc/internal/bits.h"
#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/metadata_plane.h"

static nalloc_medium_result
nalloc_medium_result_make(nalloc_medium_outcome outcome,
                          nalloc_vm_status operation_status,
                          uint16_t reclaimed_count) {
  return (nalloc_medium_result){reclaimed_count, outcome, operation_status};
}

static nalloc_medium_result
nalloc_medium_metadata_result(nalloc_metadata_transaction_result result) {
  switch (result.outcome) {
  case NALLOC_METADATA_TRANSACTION_SKIPPED:
    return nalloc_medium_result_make(NALLOC_MEDIUM_UNAVAILABLE,
                                     result.operation_status, 0U);
  case NALLOC_METADATA_TRANSACTION_RETRYABLE:
    return nalloc_medium_result_make(NALLOC_MEDIUM_RETRYABLE,
                                     result.operation_status, 0U);
  case NALLOC_METADATA_TRANSACTION_QUARANTINED:
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                     result.operation_status, 0U);
  default:
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     result.operation_status, 0U);
  }
}

static nalloc_medium_result
nalloc_medium_arena_result(nalloc_page_arena_result result) {
  switch (result.outcome) {
  case NALLOC_PAGE_ARENA_OK:
    return nalloc_medium_result_make(NALLOC_MEDIUM_OK, result.operation_status,
                                     0U);
  case NALLOC_PAGE_ARENA_NO_CAPACITY:
  case NALLOC_PAGE_ARENA_UNAVAILABLE:
  case NALLOC_PAGE_ARENA_SKIPPED:
    return nalloc_medium_result_make(NALLOC_MEDIUM_UNAVAILABLE,
                                     result.operation_status, 0U);
  case NALLOC_PAGE_ARENA_RETRYABLE:
    return nalloc_medium_result_make(NALLOC_MEDIUM_RETRYABLE,
                                     result.operation_status, 0U);
  case NALLOC_PAGE_ARENA_QUARANTINED:
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                     result.operation_status, 0U);
  default:
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     result.operation_status, 0U);
  }
}

bool nalloc_medium_runtime_is_canonical(const nalloc_medium_runtime *runtime) {
  nalloc_node_pool_components components;
  unsigned int page_shift = 0U;
  return runtime != NULL && runtime->layout != NULL && runtime->pool != NULL &&
         nalloc_vm_backend_is_complete(runtime->backend) &&
         runtime->claim_attempt_budget != 0U &&
         runtime->claim_attempt_budget <=
             NALLOC_CHUNK_CLAIM_DIRECTORY_ATTEMPT_MAX &&
         runtime->reserved == 0U &&
         nalloc_page_shift_from_size(runtime->layout->page_size, &page_shift) &&
         page_shift == runtime->layout->geometry.page_shift &&
         page_shift < sizeof(uintptr_t) * CHAR_BIT &&
         nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components);
}

static bool nalloc_medium_request_shape(const nalloc_medium_runtime *runtime,
                                        size_t size, uint16_t *page_count,
                                        size_t *span_bytes) {
  size_t aligned = 0U;
  if (page_count == NULL || span_bytes == NULL || size > UINT32_MAX ||
      !nalloc_size_align_up_checked(size, runtime->layout->page_size,
                                    &aligned) ||
      aligned / runtime->layout->page_size == 0U ||
      aligned / runtime->layout->page_size > NALLOC_CHUNK_PAGES ||
      !nalloc_size_multiply_checked(aligned / runtime->layout->page_size,
                                    runtime->layout->page_size, span_bytes)) {
    return false;
  }
  *page_count = (uint16_t)(aligned / runtime->layout->page_size);
  return true;
}

static bool nalloc_medium_descriptor_read(const nalloc_geometry_layout *layout,
                                          nalloc_page_id page,
                                          nalloc_page_descriptor *descriptor);

static nalloc_medium_result
nalloc_medium_release_active_tail(const nalloc_medium_runtime *runtime,
                                  nalloc_owner_domain *owner,
                                  nalloc_unit_slab_active *active);

static nalloc_medium_result
nalloc_medium_reconcile_unit_slab_entry(const nalloc_medium_runtime *runtime,
                                        nalloc_owner_domain *owner,
                                        uint8_t entry, bool *has_live);

nalloc_medium_result
nalloc_medium_reconcile_owner(const nalloc_medium_runtime *runtime,
                              nalloc_owner_domain *owner,
                              nalloc_unit_slab_active *active, bool *has_live) {
  if (!nalloc_medium_runtime_is_canonical(runtime) || owner == NULL ||
      has_live == NULL || !nalloc_owner_domain_is_registered(owner) ||
      !nalloc_page_arena_is_canonical(&owner->arena, runtime->layout)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  nalloc_medium_result progress =
      nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
  uint16_t reclaimed = 0U;
  if (active != NULL) {
    progress = nalloc_medium_release_active_tail(runtime, owner, active);
    if (progress.outcome != NALLOC_MEDIUM_OK) {
      return progress;
    }
  }

  bool live = false;
  for (uint8_t entry = 0U; entry < owner->arena.chunk_count; ++entry) {
    if ((owner->arena.isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) ==
        0U) {
      continue;
    }
    bool group_live = false;
    progress = nalloc_medium_reconcile_unit_slab_entry(runtime, owner, entry,
                                                       &group_live);
    if (progress.outcome != NALLOC_MEDIUM_OK ||
        progress.reclaimed_count > UINT16_MAX - reclaimed) {
      return progress.outcome != NALLOC_MEDIUM_OK
                 ? progress
                 : nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                             NALLOC_VM_OK, reclaimed);
    }
    reclaimed = (uint16_t)(reclaimed + progress.reclaimed_count);
    live = live || group_live;
  }
  *has_live = live;
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, reclaimed);
}

nalloc_medium_result
nalloc_medium_reconcile_abandoned(const nalloc_medium_runtime *runtime,
                                  nalloc_owner_domain *owner, bool *has_live) {
  return nalloc_medium_reconcile_owner(runtime, owner, NULL, has_live);
}

static bool nalloc_medium_unit_slab_entry_shape(
    const nalloc_medium_runtime *runtime, const nalloc_owner_domain *owner,
    uint8_t entry, nalloc_page_id *anchor, uint16_t *cell_count,
    size_t *payload_bytes) {
  if (entry >= owner->arena.chunk_count || anchor == NULL ||
      cell_count == NULL || payload_bytes == NULL) {
    return false;
  }
  const uint32_t first = owner->arena.entries[entry].chunk.value
                         << NALLOC_CHUNK_PAGE_SHIFT;
  if (first >= runtime->layout->geometry.page_count) {
    return false;
  }
  const uint32_t remaining = runtime->layout->geometry.page_count - first;
  const uint16_t count = remaining < NALLOC_CHUNK_PAGES
                             ? (uint16_t)remaining
                             : (uint16_t)NALLOC_CHUNK_PAGES;
  if (count == 0U ||
      !nalloc_size_multiply_checked((size_t)count, runtime->layout->page_size,
                                    payload_bytes)) {
    return false;
  }
  *anchor = nalloc_page_id_make(first);
  *cell_count = count;
  return true;
}

static nalloc_medium_result
nalloc_medium_quarantine_unit_slab(const nalloc_medium_runtime *runtime,
                                   nalloc_owner_domain *owner, uint8_t entry,
                                   nalloc_page_id anchor, uint16_t cell_count,
                                   nalloc_medium_result intended) {
  const bool quarantined = nalloc_page_arena_quarantine_reserved_run(
      &owner->arena, runtime->layout, anchor, cell_count);
  const bool released = nalloc_page_arena_release_terminal_isolation(
      &owner->arena, runtime->layout, entry);
  return quarantined && released
             ? intended
             : nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         intended.operation_status, 0U);
}

static nalloc_medium_result nalloc_medium_abort_unit_slab_prepare(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner,
    uint8_t entry, nalloc_page_id anchor, uint16_t cell_count,
    nalloc_medium_result intended) {
  return nalloc_page_arena_release_run_checked(&owner->arena, runtime->layout,
                                               anchor, cell_count) &&
                 nalloc_page_arena_restore_isolated_chunk(
                     &owner->arena, runtime->layout, entry)
             ? intended
             : nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         intended.operation_status, 0U);
}

static nalloc_medium_result
nalloc_medium_prepare_unit_slab_entry(const nalloc_medium_runtime *runtime,
                                      nalloc_owner_domain *owner,
                                      uint8_t entry) {
  nalloc_page_id anchor = nalloc_page_id_invalid();
  uint16_t cell_count = 0U;
  size_t payload_bytes = 0U;
  if (!nalloc_medium_unit_slab_entry_shape(runtime, owner, entry, &anchor,
                                           &cell_count, &payload_bytes) ||
      !nalloc_page_arena_claim_run_checked(&owner->arena, runtime->layout,
                                           anchor, cell_count)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }

  nalloc_descriptor_span_free_state payload_state =
      NALLOC_DESCRIPTOR_SPAN_FRESH;
  const nalloc_page_arena_result descriptor_prepared =
      nalloc_page_arena_prepare_reserved_run(&owner->arena, runtime->layout,
                                             runtime->backend, anchor,
                                             cell_count, &payload_state);
  if (descriptor_prepared.outcome != NALLOC_PAGE_ARENA_OK) {
    const nalloc_medium_result failure =
        nalloc_medium_arena_result(descriptor_prepared);
    return descriptor_prepared.outcome == NALLOC_PAGE_ARENA_SKIPPED ||
                   descriptor_prepared.outcome == NALLOC_PAGE_ARENA_RETRYABLE
               ? nalloc_medium_abort_unit_slab_prepare(
                     runtime, owner, entry, anchor, cell_count, failure)
               : nalloc_medium_quarantine_unit_slab(
                     runtime, owner, entry, anchor, cell_count, failure);
  }

  nalloc_unit_slab_plane_records records;
  const nalloc_metadata_transaction_result metadata =
      nalloc_unit_slab_plane_prepare(runtime->layout, runtime->backend, anchor,
                                     owner->arena.owner, &records);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    const nalloc_medium_result failure =
        nalloc_medium_metadata_result(metadata);
    return metadata.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
                   metadata.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE
               ? nalloc_medium_abort_unit_slab_prepare(
                     runtime, owner, entry, anchor, cell_count, failure)
               : nalloc_medium_quarantine_unit_slab(
                     runtime, owner, entry, anchor, cell_count, failure);
  }

  const uintptr_t payload = nalloc_geometry_page_address_unchecked(
      &runtime->layout->geometry, anchor);
  if (payload_state != NALLOC_DESCRIPTOR_SPAN_RETAINED) {
    const nalloc_vm_status committed =
        nalloc_vm_commit(runtime->backend, payload, payload_bytes);
    if (committed != NALLOC_VM_OK) {
      return nalloc_medium_quarantine_unit_slab(
          runtime, owner, entry, anchor, cell_count,
          nalloc_medium_result_make(NALLOC_MEDIUM_FAILED, committed, 0U));
    }
  }
  if (!nalloc_descriptor_span_mark_retained_checked(runtime->layout, anchor,
                                                    cell_count) ||
      !nalloc_unit_slab_plane_publish(
          &runtime->layout->geometry, anchor, owner->arena.owner,
          owner->arena.entries[entry].generation, cell_count,
          NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED, records)) {
    return nalloc_medium_quarantine_unit_slab(
        runtime, owner, entry, anchor, cell_count,
        nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK, 0U));
  }
  (void)nalloc_page_arena_advise_huge_isolated_committed(
      &owner->arena, runtime->layout, runtime->backend, entry);
  if (!nalloc_page_arena_release_run_checked(&owner->arena, runtime->layout,
                                             anchor, cell_count)) {
    return nalloc_medium_quarantine_unit_slab(
        runtime, owner, entry, anchor, cell_count,
        nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK, 0U));
  }
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
}

static nalloc_medium_result
nalloc_medium_prepare_unit_slab(const nalloc_medium_runtime *runtime,
                                nalloc_owner_domain *owner,
                                nalloc_node_pool_components components,
                                uint32_t start_group, uint16_t start_local) {
  for (uint8_t entry = 0U; entry < owner->arena.chunk_count; ++entry) {
    if (nalloc_page_arena_isolate_empty_chunk(&owner->arena, runtime->layout,
                                              entry)) {
      return nalloc_medium_prepare_unit_slab_entry(runtime, owner, entry);
    }
  }

  nalloc_chunk_id acquired = nalloc_chunk_id_invalid();
  const nalloc_page_arena_result result = nalloc_page_arena_acquire_chunk(
      &owner->arena, components.claim_directory, components.claim_groups,
      components.group_count, runtime->layout, runtime->backend, start_group,
      start_local, runtime->claim_attempt_budget, &acquired);
  (void)acquired;
  if (result.outcome != NALLOC_PAGE_ARENA_OK) {
    return nalloc_medium_arena_result(result);
  }
  const uint8_t entry = (uint8_t)(owner->arena.chunk_count - UINT8_C(1));
  if (!nalloc_page_arena_isolate_empty_chunk(&owner->arena, runtime->layout,
                                             entry)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  return nalloc_medium_prepare_unit_slab_entry(runtime, owner, entry);
}

static bool nalloc_medium_mark_returned_coverage(uint64_t coverage[8],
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

static nalloc_medium_result
nalloc_medium_drain_unit_slab_entry(const nalloc_medium_runtime *runtime,
                                    nalloc_owner_domain *owner, uint8_t entry) {
  nalloc_page_id anchor = nalloc_page_id_invalid();
  uint16_t cell_count = 0U;
  size_t payload_bytes = 0U;
  nalloc_unit_slab_plane_records records;
  if (entry >= owner->arena.chunk_count ||
      (owner->arena.isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) ==
          0U ||
      !nalloc_medium_unit_slab_entry_shape(runtime, owner, entry, &anchor,
                                           &cell_count, &payload_bytes) ||
      !nalloc_unit_slab_plane_resolve(runtime->layout, anchor, &records) ||
      !nalloc_owner_token_equal(records.head->owner, owner->arena.owner) ||
      records.head->generation != owner->arena.entries[entry].generation ||
      records.head->cell_count != cell_count ||
      records.head->flags != NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  (void)payload_bytes;

  uint64_t returned_words[NALLOC_UNIT_SLAB_WORDS];
  nalloc_unit_slab_drain_summary summary;
  if (!nalloc_unit_slab_drain_checked(records.local, records.remote, cell_count,
                                      returned_words, &summary) ||
      summary.overlap || summary.out_of_shape) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  uint64_t coverage[NALLOC_UNIT_SLAB_WORDS] = {0};
  uint16_t returned_count = 0U;
  for (uint8_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    uint64_t starts = returned_words[word];
    while (starts != 0U) {
      const uint16_t cell =
          (uint16_t)((uint16_t)word * UINT16_C(64) +
                     (uint16_t)nalloc_u64_trailing_zeroes(starts));
      const nalloc_page_id page = nalloc_page_id_make(anchor.value + cell);
      nalloc_page_descriptor descriptor;
      if (!nalloc_prepared_run_descriptor_resolve(runtime->layout, page,
                                                  &descriptor)) {
        return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         NALLOC_VM_OK, 0U);
      }
      const uint16_t count =
          (uint16_t)nalloc_page_descriptor_prepared_run_page_count(descriptor);
      if (!nalloc_medium_mark_returned_coverage(coverage, cell, count) ||
          !nalloc_page_arena_reserved_run_is_canonical(
              &owner->arena, runtime->layout, page, count)) {
        return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         NALLOC_VM_OK, 0U);
      }
      ++returned_count;
      starts &= starts - UINT64_C(1);
    }
  }

  for (uint8_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    uint64_t starts = returned_words[word];
    while (starts != 0U) {
      const uint16_t cell =
          (uint16_t)((uint16_t)word * UINT16_C(64) +
                     (uint16_t)nalloc_u64_trailing_zeroes(starts));
      const nalloc_page_id page = nalloc_page_id_make(anchor.value + cell);
      nalloc_page_descriptor descriptor;
      if (!nalloc_prepared_run_descriptor_resolve(runtime->layout, page,
                                                  &descriptor)) {
        return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         NALLOC_VM_OK, 0U);
      }
      const uint16_t count =
          (uint16_t)nalloc_page_descriptor_prepared_run_page_count(descriptor);
      if (!nalloc_prepared_run_descriptor_retire_checked(runtime->layout, page,
                                                         descriptor) ||
          !nalloc_page_arena_release_run_checked(&owner->arena, runtime->layout,
                                                 page, count)) {
        return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         NALLOC_VM_OK, 0U);
      }
      starts &= starts - UINT64_C(1);
    }
  }
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK,
                                   returned_count);
}

static nalloc_medium_result
nalloc_medium_reconcile_unit_slab_entry(const nalloc_medium_runtime *runtime,
                                        nalloc_owner_domain *owner,
                                        uint8_t entry, bool *has_live) {
  if (has_live == NULL) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  const nalloc_medium_result drained =
      nalloc_medium_drain_unit_slab_entry(runtime, owner, entry);
  if (drained.outcome != NALLOC_MEDIUM_OK) {
    return drained;
  }

  nalloc_page_id anchor = nalloc_page_id_invalid();
  uint16_t cell_count = 0U;
  size_t payload_bytes = 0U;
  nalloc_unit_slab_plane_records records;
  nalloc_chunk_page_bitmap *bitmap = NULL;
  if (!nalloc_medium_unit_slab_entry_shape(runtime, owner, entry, &anchor,
                                           &cell_count, &payload_bytes) ||
      !nalloc_unit_slab_plane_resolve(runtime->layout, anchor, &records) ||
      !nalloc_page_arena_isolated_bitmap_checked(&owner->arena, runtime->layout,
                                                 entry, &bitmap)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     drained.reclaimed_count);
  }
  (void)payload_bytes;

  uint64_t coverage[NALLOC_UNIT_SLAB_WORDS] = {0};
  bool live = false;
  for (uint16_t cell = 0U; cell < cell_count; ++cell) {
    const nalloc_page_id page = nalloc_page_id_make(anchor.value + cell);
    nalloc_page_descriptor descriptor;
    if (!nalloc_medium_descriptor_read(runtime->layout, page, &descriptor)) {
      return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                       drained.reclaimed_count);
    }
    if (nalloc_page_descriptor_kind(descriptor) == NALLOC_PAGE_KIND_RETAINED) {
      continue;
    }
    if (nalloc_page_descriptor_kind(descriptor) !=
            NALLOC_PAGE_KIND_PREPARED_RUN ||
        !nalloc_prepared_run_descriptor_resolve(runtime->layout, page,
                                                &descriptor)) {
      return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                       drained.reclaimed_count);
    }
    const uint16_t page_count =
        (uint16_t)nalloc_page_descriptor_prepared_run_page_count(descriptor);
    if (!nalloc_medium_mark_returned_coverage(coverage, cell, page_count) ||
        !nalloc_chunk_page_bitmap_run_is_allocated(
            bitmap, nalloc_chunk_page_id_make(cell), page_count)) {
      return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                       drained.reclaimed_count);
    }
    live = true;
  }

  uint16_t cell = 0U;
  while (cell < cell_count) {
    const bool covered = (coverage[cell / UINT16_C(64)] &
                          (UINT64_C(1) << (cell % UINT16_C(64)))) != 0U;
    const bool available =
        nalloc_chunk_page_bitmap_page_is_available_unchecked(bitmap, cell);
    if (covered && available) {
      return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                       drained.reclaimed_count);
    }
    if (covered || available) {
      ++cell;
      continue;
    }
    const uint16_t first = cell;
    do {
      ++cell;
      if (cell == cell_count) {
        break;
      }
      const bool next_covered = (coverage[cell / UINT16_C(64)] &
                                 (UINT64_C(1) << (cell % UINT16_C(64)))) != 0U;
      const bool next_available =
          nalloc_chunk_page_bitmap_page_is_available_unchecked(bitmap, cell);
      if (next_covered || next_available) {
        break;
      }
    } while (true);
    if (!nalloc_page_arena_release_run_checked(
            &owner->arena, runtime->layout,
            nalloc_page_id_make(anchor.value + first),
            (uint16_t)(cell - first))) {
      return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                       drained.reclaimed_count);
    }
  }

  if (live) {
    *has_live = true;
    return drained;
  }
  uint64_t pending_words[NALLOC_UNIT_SLAB_WORDS];
  nalloc_unit_slab_drain_summary pending;
  if (!nalloc_unit_slab_returns_snapshot_checked(
          records.local, records.remote, cell_count, pending_words, &pending) ||
      pending.overlap || pending.out_of_shape ||
      !nalloc_unit_slab_returned_words_are_empty(pending_words) ||
      nalloc_chunk_page_bitmap_available(bitmap) != cell_count ||
      !nalloc_unit_slab_plane_restore(records) ||
      !nalloc_page_arena_restore_isolated_chunk(&owner->arena, runtime->layout,
                                                entry)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     drained.reclaimed_count);
  }
  *has_live = false;
  return drained;
}

static nalloc_medium_result
nalloc_medium_release_active_tail(const nalloc_medium_runtime *runtime,
                                  nalloc_owner_domain *owner,
                                  nalloc_unit_slab_active *active) {
  const nalloc_unit_slab_active old = *active;
  *active = (nalloc_unit_slab_active){0};
  if (old.remaining_pages == 0U) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
  }
  const nalloc_chunk_id chunk =
      nalloc_geometry_chunk_id_unchecked(old.next_page);
  uint8_t entry = 0U;
  if (!nalloc_page_arena_isolated_entry_checked(&owner->arena, chunk, &entry) ||
      !nalloc_prepared_run_range_is_retained(runtime->layout, old.next_page,
                                             old.remaining_pages) ||
      !nalloc_page_arena_reserved_run_is_canonical(
          &owner->arena, runtime->layout, old.next_page,
          (uint16_t)old.remaining_pages) ||
      !nalloc_page_arena_release_run_checked(&owner->arena, runtime->layout,
                                             old.next_page,
                                             (uint16_t)old.remaining_pages)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  (void)entry;
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
}

static nalloc_medium_result nalloc_medium_consume_isolated_range(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner,
    nalloc_unit_slab_active *active, uint16_t page_count, size_t size,
    uintptr_t *address, uint16_t reclaimed_count) {
  nalloc_page_id first = nalloc_page_id_invalid();
  uint16_t count = 0U;
  uint8_t entry = 0U;
  if (!nalloc_page_arena_allocate_isolated_range(
          &owner->arena, runtime->layout, owner->arena.cursor, page_count,
          &first, &count, &entry)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_UNAVAILABLE, NALLOC_VM_OK,
                                     reclaimed_count);
  }
  nalloc_page_id anchor = nalloc_page_id_invalid();
  uint16_t cells = 0U;
  size_t bytes = 0U;
  nalloc_unit_slab_plane_records records;
  if (!nalloc_medium_unit_slab_entry_shape(runtime, owner, entry, &anchor,
                                           &cells, &bytes) ||
      !nalloc_unit_slab_plane_resolve(runtime->layout, anchor, &records) ||
      !nalloc_owner_token_equal(records.head->owner, owner->arena.owner) ||
      records.head->generation != owner->arena.entries[entry].generation ||
      records.head->cell_count != cells ||
      !nalloc_prepared_run_range_is_retained(runtime->layout, first, count)) {
    (void)nalloc_page_arena_release_run_checked(&owner->arena, runtime->layout,
                                                first, count);
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     reclaimed_count);
  }
  (void)bytes;
  nalloc_unit_slab_active candidate = {
      .next_page = first,
      .remaining_pages = count,
  };
  if (!nalloc_medium_allocate_prepared_unchecked(runtime, &candidate,
                                                 page_count, size, address)) {
    (void)nalloc_page_arena_release_run_checked(&owner->arena, runtime->layout,
                                                first, count);
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     reclaimed_count);
  }
  *active = candidate;
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK,
                                   reclaimed_count);
}

nalloc_medium_result nalloc_medium_allocate_prepared_transition(
    const nalloc_medium_runtime *runtime, nalloc_owner_domain *owner,
    nalloc_unit_slab_active *active, uint32_t start_group, uint16_t start_local,
    uint16_t page_count, size_t size, uintptr_t *address) {
  uint16_t checked_pages = 0U;
  size_t span_bytes = 0U;
  nalloc_node_pool_components components;
  if (!nalloc_medium_runtime_is_canonical(runtime) || owner == NULL ||
      active == NULL || address == NULL ||
      !nalloc_owner_domain_is_registered(owner) ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components) ||
      start_group >= components.group_count ||
      start_local >= NALLOC_CHUNK_CLAIM_CAPACITY ||
      !nalloc_medium_request_shape(runtime, size, &checked_pages,
                                   &span_bytes) ||
      checked_pages != page_count) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  (void)span_bytes;

  nalloc_medium_result progress =
      nalloc_medium_release_active_tail(runtime, owner, active);
  if (progress.outcome != NALLOC_MEDIUM_OK) {
    return progress;
  }
  uint16_t reclaimed = 0U;
  for (uint8_t entry = 0U; entry < owner->arena.chunk_count; ++entry) {
    if ((owner->arena.isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) ==
        0U) {
      continue;
    }
    progress = nalloc_medium_drain_unit_slab_entry(runtime, owner, entry);
    if (progress.outcome != NALLOC_MEDIUM_OK ||
        progress.reclaimed_count > UINT16_MAX - reclaimed) {
      return progress.outcome != NALLOC_MEDIUM_OK
                 ? progress
                 : nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                             NALLOC_VM_OK, reclaimed);
    }
    reclaimed = (uint16_t)(reclaimed + progress.reclaimed_count);
  }

  progress = nalloc_medium_consume_isolated_range(
      runtime, owner, active, page_count, size, address, reclaimed);
  if (progress.outcome != NALLOC_MEDIUM_UNAVAILABLE) {
    return progress;
  }
  progress = nalloc_medium_prepare_unit_slab(runtime, owner, components,
                                             start_group, start_local);
  if (progress.outcome != NALLOC_MEDIUM_OK) {
    return progress;
  }
  return nalloc_medium_consume_isolated_range(
      runtime, owner, active, page_count, size, address, reclaimed);
}

static bool nalloc_medium_descriptor_read(const nalloc_geometry_layout *layout,
                                          nalloc_page_id page,
                                          nalloc_page_descriptor *descriptor) {
  uintptr_t address = 0U;
  if (descriptor == NULL ||
      !nalloc_geometry_descriptor_checked(&layout->geometry, page, &address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     address)) {
    return false;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *descriptor = *(const nalloc_page_descriptor *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}

static bool
nalloc_medium_prepared_run_read(const nalloc_medium_runtime *runtime,
                                uintptr_t address, nalloc_page_id *page,
                                nalloc_page_descriptor *descriptor,
                                nalloc_unit_slab_plane_records *records) {
  uintptr_t expected = 0U;
  if (page == NULL || descriptor == NULL || records == NULL ||
      !nalloc_geometry_page_id_checked(&runtime->layout->geometry, address,
                                       page) ||
      !nalloc_geometry_page_address_checked(&runtime->layout->geometry, *page,
                                            &expected) ||
      expected != address ||
      !nalloc_prepared_run_descriptor_resolve(runtime->layout, *page,
                                              descriptor)) {
    return false;
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(*page);
  const nalloc_page_id anchor =
      nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  const uint16_t local = nalloc_geometry_page_in_chunk_unchecked(*page).value;
  const uint32_t count =
      nalloc_page_descriptor_prepared_run_page_count(*descriptor);
  return nalloc_unit_slab_plane_resolve(runtime->layout, anchor, records) &&
         records->head->flags == NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED &&
         local < records->head->cell_count &&
         count <= (uint32_t)(records->head->cell_count - local);
}

bool nalloc_medium_prepared_usable_size(const nalloc_medium_runtime *runtime,
                                        uintptr_t address,
                                        size_t *usable_size) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  nalloc_unit_slab_plane_records records;
  size_t candidate = 0U;
  if (usable_size == NULL || !nalloc_medium_runtime_is_canonical(runtime) ||
      !nalloc_medium_prepared_run_read(runtime, address, &page, &descriptor,
                                       &records) ||
      !nalloc_size_multiply_checked(
          (size_t)nalloc_page_descriptor_prepared_run_page_count(descriptor),
          runtime->layout->page_size, &candidate)) {
    return false;
  }
  (void)page;
  (void)records;
  *usable_size = candidate;
  return true;
}

nalloc_medium_result
nalloc_medium_prepared_deallocate_checked(const nalloc_medium_runtime *runtime,
                                          nalloc_owner_domain *current_owner,
                                          uintptr_t address) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  nalloc_unit_slab_plane_records records;
  if (!nalloc_medium_runtime_is_canonical(runtime) || current_owner == NULL ||
      !nalloc_owner_domain_is_registered(current_owner) ||
      !nalloc_medium_prepared_run_read(runtime, address, &page, &descriptor,
                                       &records)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  const uint16_t start_cell =
      nalloc_geometry_page_in_chunk_unchecked(page).value;
  const bool returned =
      nalloc_owner_token_equal(records.head->owner, current_owner->arena.owner)
          ? nalloc_unit_slab_return_local_checked(
                records.local, records.head->cell_count, start_cell)
          : nalloc_unit_slab_return_remote_checked(
                records.remote, records.head->cell_count, start_cell);
  return returned
             ? nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U)
             : nalloc_medium_result_make(NALLOC_MEDIUM_INVALID, NALLOC_VM_OK,
                                         0U);
}
