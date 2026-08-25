#include "nalloc/internal/medium_runtime.h"

#include <limits.h>

#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/registry_plane.h"
#include "nalloc/internal/returned_run.h"
#include "nalloc/internal/run_plane.h"

_Static_assert(NALLOC_RUN_HEAD_FLAG_COMMITTED ==
                       NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED &&
                   NALLOC_RUN_HEAD_FLAG_ZEROED ==
                       NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED,
               "run-head and descriptor payload flags must agree");

typedef struct {
  nalloc_page_id anchor;
  uint16_t page_count;
  nalloc_run_head_record *record;
  nalloc_run_head_stamp stamp;
  nalloc_run_head_fields fields;
} nalloc_medium_live_run;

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
      aligned / runtime->layout->page_size < NALLOC_RUN_HEAD_MIN_PAGES ||
      aligned / runtime->layout->page_size > NALLOC_CHUNK_PAGES ||
      !nalloc_size_multiply_checked(aligned / runtime->layout->page_size,
                                    runtime->layout->page_size, span_bytes)) {
    return false;
  }
  *page_count = (uint16_t)(aligned / runtime->layout->page_size);
  return true;
}

nalloc_medium_result
nalloc_medium_drain_returned(const nalloc_medium_runtime *runtime,
                             nalloc_owner_domain *owner) {
  nalloc_owner_registry_record *registry = NULL;
  if (!nalloc_medium_runtime_is_canonical(runtime) || owner == NULL ||
      !nalloc_owner_domain_is_registered(owner) ||
      !nalloc_page_arena_structure_is_canonical(&owner->arena,
                                                runtime->layout) ||
      !nalloc_registry_plane_resolve_token(runtime->layout, owner->arena.owner,
                                           &registry)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  nalloc_page_id first = nalloc_page_id_invalid();
  if (nalloc_owner_registry_take_returned_runs(
          registry, owner->arena.owner, &first) != NALLOC_OWNER_REGISTRY_OK) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  const nalloc_returned_run_result reclaimed =
      nalloc_returned_run_reclaim_chain(
          &owner->arena, runtime->layout,
          (nalloc_returned_run_source){nalloc_run_plane_resolve,
                                       (void *)runtime->layout},
          first);
  if (reclaimed.outcome != NALLOC_RETURNED_RUN_OK) {
    const nalloc_owner_registry_result quarantined =
        nalloc_owner_registry_quarantine_active(registry, owner->arena.owner);
    return nalloc_medium_result_make(quarantined == NALLOC_OWNER_REGISTRY_OK
                                         ? NALLOC_MEDIUM_QUARANTINED
                                         : NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_OK, reclaimed.reclaimed_count);
  }
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK,
                                   reclaimed.reclaimed_count);
}

static bool nalloc_medium_descriptor_read(const nalloc_geometry_layout *layout,
                                          nalloc_page_id page,
                                          nalloc_page_descriptor *descriptor);

static bool nalloc_medium_fields_match_descriptor(
    const nalloc_medium_runtime *runtime, nalloc_page_descriptor descriptor,
    const nalloc_run_head_record *record, nalloc_run_head_snapshot snapshot,
    nalloc_run_head_fields *fields) {
  const uint32_t descriptor_pages =
      nalloc_page_descriptor_span_page_count(descriptor);
  const uint8_t descriptor_flags =
      nalloc_page_descriptor_span_flags(descriptor);
  const nalloc_run_head_stamp stamp = {snapshot.owner, snapshot.generation};
  size_t span_bytes = 0U;
  return fields != NULL && descriptor_pages >= NALLOC_RUN_HEAD_MIN_PAGES &&
         descriptor_pages <= NALLOC_CHUNK_PAGES &&
         (descriptor_flags & (uint8_t)~NALLOC_RUN_HEAD_FLAG_MASK) == 0U &&
         (descriptor_flags & NALLOC_RUN_HEAD_FLAG_COMMITTED) != 0U &&
         nalloc_run_head_fields_read(record, stamp, snapshot.state, fields) &&
         fields->page_count == descriptor_pages &&
         fields->returned_offset == 0U &&
         fields->alignment_shift == runtime->layout->geometry.page_shift &&
         fields->flags == descriptor_flags &&
         nalloc_size_multiply_checked((size_t)fields->page_count,
                                      runtime->layout->page_size,
                                      &span_bytes) &&
         (size_t)fields->usable_size <= span_bytes;
}

static bool nalloc_medium_run_fields_match_descriptor(
    const nalloc_medium_runtime *runtime, const nalloc_owner_domain *owner,
    nalloc_page_id anchor, nalloc_page_descriptor descriptor,
    nalloc_run_head_record *record) {
  const uint32_t descriptor_pages =
      nalloc_page_descriptor_span_page_count(descriptor);
  if (descriptor_pages < NALLOC_RUN_HEAD_MIN_PAGES ||
      descriptor_pages > NALLOC_CHUNK_PAGES ||
      !nalloc_page_arena_described_page_run_is_canonical(
          &owner->arena, runtime->layout, anchor, (uint16_t)descriptor_pages)) {
    return false;
  }

  /* A legitimate remote free advances through at most two observable
   * transitions. Each failed stable read is publisher progress; no iteration
   * waits for a paused publisher to change state. */
  for (uint8_t attempt = 0U; attempt < UINT8_C(3); ++attempt) {
    nalloc_run_head_snapshot snapshot;
    if (!nalloc_run_head_snapshot_read(record, &snapshot) ||
        !nalloc_owner_token_equal(snapshot.owner, owner->arena.owner) ||
        (snapshot.state != NALLOC_RUN_HEAD_LIVE &&
         snapshot.state != NALLOC_RUN_HEAD_RETURNING &&
         snapshot.state != NALLOC_RUN_HEAD_RETURNED)) {
      return false;
    }
    nalloc_run_head_fields fields;
    if (!nalloc_medium_fields_match_descriptor(runtime, descriptor, record,
                                               snapshot, &fields)) {
      continue;
    }
    return true;
  }
  return false;
}

nalloc_medium_result
nalloc_medium_reconcile_abandoned(const nalloc_medium_runtime *runtime,
                                  nalloc_owner_domain *owner, bool *has_live) {
  if (!nalloc_medium_runtime_is_canonical(runtime) || owner == NULL ||
      has_live == NULL || !nalloc_owner_domain_is_registered(owner) ||
      !nalloc_page_arena_is_canonical(&owner->arena, runtime->layout)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  const nalloc_medium_result drained =
      nalloc_medium_drain_returned(runtime, owner);
  if (drained.outcome != NALLOC_MEDIUM_OK) {
    return drained;
  }

  bool live = false;
  for (uint8_t entry = 0U; entry < owner->arena.chunk_count; ++entry) {
    if ((owner->arena.described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) ==
        0U) {
      continue;
    }
    const uint32_t chunk_first = owner->arena.entries[entry].chunk.value
                                 << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t remaining =
        runtime->layout->geometry.page_count - chunk_first;
    const uint16_t page_count = remaining < NALLOC_CHUNK_PAGES
                                    ? (uint16_t)remaining
                                    : (uint16_t)NALLOC_CHUNK_PAGES;
    uint16_t local = 0U;
    while (local < page_count) {
      const nalloc_page_id page = nalloc_page_id_make(chunk_first + local);
      nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
      if (!nalloc_medium_descriptor_read(runtime->layout, page, &descriptor)) {
        return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         NALLOC_VM_OK, drained.reclaimed_count);
      }
      const nalloc_page_kind kind = nalloc_page_descriptor_kind(descriptor);
      if (nalloc_page_descriptor_is_free(descriptor) ||
          kind == NALLOC_PAGE_KIND_SLAB) {
        ++local;
        continue;
      }
      if (kind != NALLOC_PAGE_KIND_PAGE_RUN ||
          !nalloc_page_id_equal(
              page, nalloc_page_descriptor_span_anchor(descriptor))) {
        return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         NALLOC_VM_OK, drained.reclaimed_count);
      }
      nalloc_run_head_record *record = NULL;
      if (!nalloc_run_plane_resolve((void *)runtime->layout, page, &record) ||
          record == NULL ||
          !nalloc_medium_run_fields_match_descriptor(runtime, owner, page,
                                                     descriptor, record)) {
        return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         NALLOC_VM_OK, drained.reclaimed_count);
      }
      live = true;
      local = (uint16_t)(local +
                         nalloc_page_descriptor_span_page_count(descriptor));
    }
  }
  *has_live = live;
  return drained;
}

static bool nalloc_medium_reserve(nalloc_page_arena *arena,
                                  const nalloc_geometry_layout *layout,
                                  uint16_t page_count, nalloc_page_id *page) {
  return arena->chunk_count != 0U &&
         nalloc_page_arena_allocate_run(arena, layout, arena->cursor,
                                        page_count, page);
}

// Lifecycle policy dimensions deliberately retain their compact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_medium_result
nalloc_medium_reserve_with_refill(const nalloc_medium_runtime *runtime,
                                  nalloc_owner_domain *owner,
                                  uint32_t start_group, uint16_t start_local,
                                  uint16_t page_count, nalloc_page_id *page) {
  if (nalloc_medium_reserve(&owner->arena, runtime->layout, page_count, page)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
  }

  const nalloc_medium_result drained =
      nalloc_medium_drain_returned(runtime, owner);
  if (drained.outcome != NALLOC_MEDIUM_OK) {
    return drained;
  }
  if (nalloc_medium_reserve(&owner->arena, runtime->layout, page_count, page)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK,
                                     drained.reclaimed_count);
  }

  nalloc_node_pool_components components;
  if (!nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components) ||
      start_group >= components.group_count ||
      start_local >= NALLOC_CHUNK_CLAIM_CAPACITY) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  nalloc_chunk_id acquired = nalloc_chunk_id_invalid();
  const nalloc_page_arena_result refill = nalloc_page_arena_acquire_chunk(
      &owner->arena, components.claim_directory, components.claim_groups,
      components.group_count, runtime->layout, runtime->backend, start_group,
      start_local, runtime->claim_attempt_budget, &acquired);
  if (refill.outcome != NALLOC_PAGE_ARENA_OK) {
    return nalloc_medium_arena_result(refill);
  }
  const uint8_t entry = (uint8_t)(owner->arena.chunk_count - UINT8_C(1));
  if (!nalloc_page_arena_allocate_run(&owner->arena, runtime->layout, entry,
                                      page_count, page)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_UNAVAILABLE, NALLOC_VM_OK,
                                     0U);
  }
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK,
                                   drained.reclaimed_count);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static nalloc_medium_result nalloc_medium_abort_reserved(
    nalloc_owner_domain *owner, const nalloc_geometry_layout *layout,
    nalloc_page_id page, uint16_t page_count, nalloc_medium_result failure) {
  return nalloc_page_arena_release_run_checked(&owner->arena, layout, page,
                                               page_count)
             ? failure
             : nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         failure.operation_status, 0U);
}

static nalloc_medium_result
nalloc_medium_abort_live(nalloc_run_head_record *record,
                         nalloc_run_head_stamp stamp, nalloc_page_arena *arena,
                         const nalloc_geometry_layout *layout,
                         nalloc_page_id page, uint16_t page_count,
                         nalloc_page_arena_result publication) {
  if (nalloc_run_head_begin_retire(record, stamp, NALLOC_RUN_HEAD_LIVE) !=
      NALLOC_RUN_HEAD_OK) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  (void)nalloc_page_arena_quarantine_reserved_run(arena, layout, page,
                                                  page_count);
  (void)nalloc_run_head_quarantine(record, stamp, NALLOC_RUN_HEAD_RETIRING);
  return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                   publication.operation_status, 0U);
}

// Public policy dimensions deliberately retain their specified domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_medium_result
nalloc_medium_allocate(const nalloc_medium_runtime *runtime,
                       nalloc_owner_domain *owner, uint32_t start_group,
                       uint16_t start_local, size_t size, uintptr_t *address) {
  uint16_t page_count = 0U;
  size_t span_bytes = 0U;
  nalloc_node_pool_components components;
  if (!nalloc_medium_runtime_is_canonical(runtime) || owner == NULL ||
      address == NULL || !nalloc_owner_domain_is_registered(owner) ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components) ||
      start_group >= components.group_count ||
      start_local >= NALLOC_CHUNK_CLAIM_CAPACITY) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  if (!nalloc_medium_request_shape(runtime, size, &page_count, &span_bytes)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_UNSUPPORTED_SIZE,
                                     NALLOC_VM_OK, 0U);
  }

  nalloc_page_id page = nalloc_page_id_invalid();
  const nalloc_medium_result reserved = nalloc_medium_reserve_with_refill(
      runtime, owner, start_group, start_local, page_count, &page);
  if (reserved.outcome != NALLOC_MEDIUM_OK) {
    return reserved;
  }

  nalloc_run_head_record *record = NULL;
  const nalloc_metadata_transaction_result prepared = nalloc_run_plane_prepare(
      runtime->layout, page, owner->arena.owner, runtime->backend, &record);
  if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    if (prepared.outcome == NALLOC_METADATA_TRANSACTION_QUARANTINED ||
        prepared.outcome == NALLOC_METADATA_TRANSACTION_INVALID) {
      /* The arithmetic head belongs to an uncertain metadata unit. Retain its
       * logical run instead of selecting the same unusable head repeatedly. */
      return nalloc_medium_metadata_result(prepared);
    }
    return nalloc_medium_abort_reserved(
        owner, runtime->layout, page, page_count,
        nalloc_medium_metadata_result(prepared));
  }

  nalloc_descriptor_span_free_state payload_state =
      NALLOC_DESCRIPTOR_SPAN_FRESH;
  const nalloc_page_arena_result payload_prepared =
      nalloc_page_arena_prepare_reserved_run(&owner->arena, runtime->layout,
                                             runtime->backend, page, page_count,
                                             &payload_state);
  if (payload_prepared.outcome != NALLOC_PAGE_ARENA_OK) {
    const nalloc_medium_result failure =
        nalloc_medium_arena_result(payload_prepared);
    if (payload_prepared.outcome == NALLOC_PAGE_ARENA_SKIPPED ||
        payload_prepared.outcome == NALLOC_PAGE_ARENA_RETRYABLE) {
      return nalloc_medium_abort_reserved(owner, runtime->layout, page,
                                          page_count, failure);
    }
    return failure;
  }

  const uintptr_t payload =
      nalloc_geometry_page_address_unchecked(&runtime->layout->geometry, page);
  if (payload_state != NALLOC_DESCRIPTOR_SPAN_RETAINED) {
    const nalloc_vm_status committed =
        nalloc_vm_commit(runtime->backend, payload, span_bytes);
    if (committed != NALLOC_VM_OK) {
      return nalloc_page_arena_quarantine_reserved_run(
                 &owner->arena, runtime->layout, page, page_count)
                 ? nalloc_medium_result_make(NALLOC_MEDIUM_FAILED, committed,
                                             0U)
                 : nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                             committed, 0U);
    }
  }

  nalloc_run_head_stamp stamp = {0};
  const uint8_t payload_flags =
      (uint8_t)(NALLOC_RUN_HEAD_FLAG_COMMITTED |
                (payload_state == NALLOC_DESCRIPTOR_SPAN_FRESH
                     ? NALLOC_RUN_HEAD_FLAG_ZEROED
                     : 0U));
  const nalloc_run_head_fields fields = {
      .usable_size = (uint32_t)size,
      .page_count = page_count,
      .returned_offset = 0U,
      .numa_node = 0U,
      .alignment_shift = (uint8_t)runtime->layout->geometry.page_shift,
      .flags = payload_flags,
  };
  if (record == NULL ||
      nalloc_run_head_activate(record, owner->arena.owner, fields, &stamp) !=
          NALLOC_RUN_HEAD_OK) {
    /* A terminal or unexpectedly occupied head cannot be selected again by
     * this owner. Retain its logical run rather than recycling it. */
    (void)nalloc_page_arena_quarantine_reserved_run(
        &owner->arena, runtime->layout, page, page_count);
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }

  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (!nalloc_page_descriptor_make_page_run(
          (nalloc_span_descriptor_fields){page, page_count, payload_flags},
          &descriptor)) {
    return nalloc_medium_abort_live(
        record, stamp, &owner->arena, runtime->layout, page, page_count,
        (nalloc_page_arena_result){NALLOC_PAGE_ARENA_INVALID,
                                   NALLOC_VM_INVALID_ARGUMENT});
  }
  const nalloc_page_arena_result published =
      nalloc_page_arena_publish_prepared_run(&owner->arena, runtime->layout,
                                             page, page_count, descriptor);
  if (published.outcome != NALLOC_PAGE_ARENA_OK) {
    return nalloc_medium_abort_live(record, stamp, &owner->arena,
                                    runtime->layout, page, page_count,
                                    published);
  }
  (void)nalloc_page_arena_advise_huge_if_full(&owner->arena, runtime->layout,
                                              runtime->backend, page);
  *address = payload;
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK,
                                   reserved.reclaimed_count);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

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

static bool nalloc_medium_live_run_read(const nalloc_medium_runtime *runtime,
                                        uintptr_t address,
                                        nalloc_medium_live_run *run) {
  nalloc_page_id page = nalloc_page_id_invalid();
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  nalloc_run_head_snapshot snapshot;
  uintptr_t expected_address = 0U;
  if (run == NULL ||
      !nalloc_geometry_page_id_checked(&runtime->layout->geometry, address,
                                       &page) ||
      !nalloc_medium_descriptor_read(runtime->layout, page, &descriptor) ||
      nalloc_page_descriptor_kind(descriptor) != NALLOC_PAGE_KIND_PAGE_RUN) {
    return false;
  }
  run->anchor = nalloc_page_descriptor_span_anchor(descriptor);
  const uint32_t descriptor_pages =
      nalloc_page_descriptor_span_page_count(descriptor);
  if (!nalloc_run_plane_resolve((void *)runtime->layout, run->anchor,
                                &run->record) ||
      !nalloc_run_head_snapshot_read(run->record, &snapshot) ||
      snapshot.state != NALLOC_RUN_HEAD_LIVE) {
    return false;
  }
  run->stamp = (nalloc_run_head_stamp){snapshot.owner, snapshot.generation};
  if (!nalloc_medium_fields_match_descriptor(runtime, descriptor, run->record,
                                             snapshot, &run->fields) ||
      !nalloc_geometry_page_address_checked(&runtime->layout->geometry,
                                            run->anchor, &expected_address) ||
      expected_address != address) {
    return false;
  }
  run->page_count = (uint16_t)descriptor_pages;
  return true;
}

bool nalloc_medium_usable_size(const nalloc_medium_runtime *runtime,
                               uintptr_t address, size_t *usable_size) {
  nalloc_medium_live_run run;
  if (usable_size == NULL || !nalloc_medium_runtime_is_canonical(runtime) ||
      !nalloc_medium_live_run_read(runtime, address, &run)) {
    return false;
  }
  *usable_size = (size_t)run.page_count * (size_t)runtime->layout->page_size;
  return true;
}

static nalloc_medium_result
nalloc_medium_abort_resize(nalloc_medium_live_run run,
                           nalloc_medium_result intended) {
  return nalloc_run_head_abort_resize(run.record, run.stamp) ==
                 NALLOC_RUN_HEAD_OK
             ? intended
             : nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED,
                                         intended.operation_status, 0U);
}

static nalloc_medium_result
nalloc_medium_quarantine_resize(nalloc_medium_live_run run,
                                nalloc_vm_status operation_status) {
  (void)nalloc_run_head_quarantine(run.record, run.stamp,
                                   NALLOC_RUN_HEAD_INITIALIZING);
  return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, operation_status,
                                   0U);
}

/* Resize deliberately retains the realloc address/size order. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_medium_result
nalloc_medium_resize_in_place(const nalloc_medium_runtime *runtime,
                              nalloc_owner_domain *owner, uintptr_t address,
                              size_t size) {
  uint16_t new_page_count = 0U;
  size_t new_span_bytes = 0U;
  nalloc_medium_live_run run;
  if (!nalloc_medium_runtime_is_canonical(runtime) || owner == NULL ||
      !nalloc_owner_domain_is_registered(owner) ||
      !nalloc_medium_live_run_read(runtime, address, &run)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  if (!nalloc_medium_request_shape(runtime, size, &new_page_count,
                                   &new_span_bytes)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_UNSUPPORTED_SIZE,
                                     NALLOC_VM_OK, 0U);
  }
  if (!nalloc_owner_token_equal(run.stamp.owner, owner->arena.owner)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_UNAVAILABLE, NALLOC_VM_OK,
                                     0U);
  }
  if (new_page_count == run.page_count) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
  }
  const nalloc_chunk_page_id local =
      nalloc_geometry_page_in_chunk_unchecked(run.anchor);
  if (new_page_count > (uint16_t)(NALLOC_CHUNK_PAGES - (uint32_t)local.value)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_UNAVAILABLE, NALLOC_VM_OK,
                                     0U);
  }

  nalloc_run_head_fields old_fields;
  if (nalloc_run_head_begin_resize(run.record, run.stamp, &old_fields) !=
      NALLOC_RUN_HEAD_OK) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_RETRYABLE, NALLOC_VM_OK, 0U);
  }
  if (old_fields.page_count != run.page_count ||
      old_fields.flags != run.fields.flags) {
    return nalloc_medium_quarantine_resize(run, NALLOC_VM_OK);
  }

  nalloc_page_id suffix = nalloc_page_id_invalid();
  uint16_t suffix_page_count = 0U;
  if (new_page_count > run.page_count) {
    suffix = nalloc_page_id_make(run.anchor.value + run.page_count);
    suffix_page_count = (uint16_t)(new_page_count - run.page_count);
    if (!nalloc_page_arena_claim_run_checked(&owner->arena, runtime->layout,
                                             suffix, suffix_page_count)) {
      return nalloc_medium_abort_resize(
          run, nalloc_medium_result_make(NALLOC_MEDIUM_UNAVAILABLE,
                                         NALLOC_VM_OK, 0U));
    }

    nalloc_descriptor_span_free_state suffix_state =
        NALLOC_DESCRIPTOR_SPAN_FRESH;
    const nalloc_page_arena_result prepared =
        nalloc_page_arena_prepare_reserved_run(
            &owner->arena, runtime->layout, runtime->backend, suffix,
            suffix_page_count, &suffix_state);
    if (prepared.outcome != NALLOC_PAGE_ARENA_OK) {
      const nalloc_medium_result failure = nalloc_medium_arena_result(prepared);
      if (prepared.outcome == NALLOC_PAGE_ARENA_SKIPPED ||
          prepared.outcome == NALLOC_PAGE_ARENA_RETRYABLE) {
        if (!nalloc_page_arena_release_run_checked(
                &owner->arena, runtime->layout, suffix, suffix_page_count)) {
          return nalloc_medium_quarantine_resize(run,
                                                 prepared.operation_status);
        }
        return nalloc_medium_abort_resize(run, failure);
      }
      return nalloc_medium_quarantine_resize(run, prepared.operation_status);
    }

    if (suffix_state != NALLOC_DESCRIPTOR_SPAN_RETAINED) {
      uintptr_t suffix_address = 0U;
      size_t suffix_bytes = 0U;
      if (!nalloc_geometry_page_address_checked(&runtime->layout->geometry,
                                                suffix, &suffix_address) ||
          !nalloc_size_multiply_checked((size_t)suffix_page_count,
                                        runtime->layout->page_size,
                                        &suffix_bytes)) {
        return nalloc_medium_quarantine_resize(run, NALLOC_VM_INVALID_ARGUMENT);
      }
      const nalloc_vm_status committed =
          nalloc_vm_commit(runtime->backend, suffix_address, suffix_bytes);
      if (committed != NALLOC_VM_OK) {
        if (!nalloc_page_arena_quarantine_reserved_run(
                &owner->arena, runtime->layout, suffix, suffix_page_count)) {
          return nalloc_medium_quarantine_resize(run, committed);
        }
        return nalloc_medium_abort_resize(
            run,
            nalloc_medium_result_make(NALLOC_MEDIUM_FAILED, committed, 0U));
      }
    }
  }

  const uint8_t resized_flags = NALLOC_RUN_HEAD_FLAG_COMMITTED;
  nalloc_page_descriptor old_descriptor = nalloc_page_descriptor_unused();
  nalloc_page_descriptor new_descriptor = nalloc_page_descriptor_unused();
  if (!nalloc_page_descriptor_make_page_run(
          (nalloc_span_descriptor_fields){run.anchor, run.page_count,
                                          run.fields.flags},
          &old_descriptor) ||
      !nalloc_page_descriptor_make_page_run(
          (nalloc_span_descriptor_fields){run.anchor, new_page_count,
                                          resized_flags},
          &new_descriptor) ||
      !nalloc_page_arena_resize_described_run_checked(
          &owner->arena, runtime->layout, run.anchor, run.page_count,
          old_descriptor, new_page_count, new_descriptor)) {
    if (suffix_page_count != 0U) {
      (void)nalloc_page_arena_quarantine_reserved_run(
          &owner->arena, runtime->layout, suffix, suffix_page_count);
    }
    return nalloc_medium_quarantine_resize(run, NALLOC_VM_OK);
  }

  nalloc_run_head_fields new_fields = old_fields;
  new_fields.usable_size = (uint32_t)size;
  new_fields.page_count = new_page_count;
  new_fields.flags = resized_flags;
  if (nalloc_run_head_finish_resize(run.record, run.stamp, new_fields) !=
      NALLOC_RUN_HEAD_OK) {
    return nalloc_medium_quarantine_resize(run, NALLOC_VM_OK);
  }
  if (new_page_count > run.page_count) {
    (void)nalloc_page_arena_advise_huge_if_full(&owner->arena, runtime->layout,
                                                runtime->backend, run.anchor);
  }
  (void)new_span_bytes;
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static nalloc_medium_result
nalloc_medium_retire_local(const nalloc_medium_runtime *runtime,
                           nalloc_owner_domain *owner,
                           nalloc_medium_live_run run) {
  if (nalloc_run_head_begin_retire(
          run.record, run.stamp, NALLOC_RUN_HEAD_LIVE) != NALLOC_RUN_HEAD_OK) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  if (!nalloc_page_arena_release_described_run_checked(
          &owner->arena, runtime->layout, run.anchor, run.page_count)) {
    (void)nalloc_run_head_quarantine(run.record, run.stamp,
                                     NALLOC_RUN_HEAD_RETIRING);
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  if (nalloc_run_head_finish_retire(run.record, run.stamp) !=
      NALLOC_RUN_HEAD_OK) {
    (void)nalloc_run_head_quarantine(run.record, run.stamp,
                                     NALLOC_RUN_HEAD_RETIRING);
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
}

nalloc_medium_result
nalloc_medium_deallocate(const nalloc_medium_runtime *runtime,
                         nalloc_owner_domain *current_owner,
                         uintptr_t address) {
  nalloc_medium_live_run run;
  if (!nalloc_medium_runtime_is_canonical(runtime) || current_owner == NULL ||
      !nalloc_owner_domain_is_registered(current_owner) ||
      !nalloc_medium_live_run_read(runtime, address, &run)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT, 0U);
  }
  if (nalloc_owner_token_equal(run.stamp.owner, current_owner->arena.owner)) {
    return nalloc_medium_retire_local(runtime, current_owner, run);
  }

  nalloc_owner_registry_record *registry = NULL;
  if (!nalloc_registry_plane_resolve_token(runtime->layout, run.stamp.owner,
                                           &registry)) {
    return nalloc_medium_result_make(NALLOC_MEDIUM_QUARANTINED, NALLOC_VM_OK,
                                     0U);
  }
  const nalloc_owner_registry_result returned =
      nalloc_owner_registry_return_run(registry, run.stamp.owner, run.anchor,
                                       run.record, run.stamp);
  switch (returned) {
  case NALLOC_OWNER_REGISTRY_OK:
    return nalloc_medium_result_make(NALLOC_MEDIUM_OK, NALLOC_VM_OK, 0U);
  case NALLOC_OWNER_REGISTRY_PUBLISHER_EXHAUSTED:
    return nalloc_medium_result_make(NALLOC_MEDIUM_RETRYABLE, NALLOC_VM_OK, 0U);
  case NALLOC_OWNER_REGISTRY_STATE_MISMATCH:
    return nalloc_medium_result_make(NALLOC_MEDIUM_INVALID, NALLOC_VM_OK, 0U);
  default:
    return nalloc_medium_result_make(
        returned == NALLOC_OWNER_REGISTRY_QUEUE_EXHAUSTED
            ? NALLOC_MEDIUM_QUARANTINED
            : NALLOC_MEDIUM_INVALID,
        NALLOC_VM_OK, 0U);
  }
}
