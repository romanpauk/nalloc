#include "nalloc/internal/small_runtime.h"

#include "nalloc/internal/medium_runtime.h"
#include "nalloc/internal/owner_recovery.h"
#include "nalloc/internal/registry_plane.h"

static nalloc_small_result
nalloc_small_result_make(nalloc_small_outcome outcome,
                         nalloc_vm_status operation_status) {
  return (nalloc_small_result){outcome, operation_status};
}

static nalloc_small_result
nalloc_small_from_slab_result(nalloc_small_slab_result result) {
  switch (result.outcome) {
  case NALLOC_SMALL_SLAB_OK:
    return nalloc_small_result_make(NALLOC_SMALL_OK, result.operation_status);
  case NALLOC_SMALL_SLAB_NO_CAPACITY:
  case NALLOC_SMALL_SLAB_SKIPPED:
    return nalloc_small_result_make(NALLOC_SMALL_UNAVAILABLE,
                                    result.operation_status);
  case NALLOC_SMALL_SLAB_RETRYABLE:
    return nalloc_small_result_make(NALLOC_SMALL_RETRYABLE,
                                    result.operation_status);
  case NALLOC_SMALL_SLAB_QUARANTINED:
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED,
                                    result.operation_status);
  case NALLOC_SMALL_SLAB_FAILED:
    return nalloc_small_result_make(NALLOC_SMALL_FAILED,
                                    result.operation_status);
  default:
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    result.operation_status);
  }
}

static nalloc_small_result
nalloc_small_arena_result(nalloc_page_arena_result result) {
  switch (result.outcome) {
  case NALLOC_PAGE_ARENA_OK:
    return nalloc_small_result_make(NALLOC_SMALL_OK, result.operation_status);
  case NALLOC_PAGE_ARENA_NO_CAPACITY:
  case NALLOC_PAGE_ARENA_UNAVAILABLE:
  case NALLOC_PAGE_ARENA_SKIPPED:
    return nalloc_small_result_make(NALLOC_SMALL_UNAVAILABLE,
                                    result.operation_status);
  case NALLOC_PAGE_ARENA_RETRYABLE:
    return nalloc_small_result_make(NALLOC_SMALL_RETRYABLE,
                                    result.operation_status);
  case NALLOC_PAGE_ARENA_QUARANTINED:
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED,
                                    result.operation_status);
  default:
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    result.operation_status);
  }
}

static nalloc_small_result
nalloc_small_domain_result(nalloc_owner_domain_result result) {
  switch (result) {
  case NALLOC_OWNER_DOMAIN_OK:
    return nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK);
  case NALLOC_OWNER_DOMAIN_UNAVAILABLE:
    return nalloc_small_result_make(NALLOC_SMALL_UNAVAILABLE, NALLOC_VM_OK);
  case NALLOC_OWNER_DOMAIN_NOT_EMPTY:
    return nalloc_small_result_make(NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK);
  case NALLOC_OWNER_DOMAIN_QUARANTINED:
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  default:
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
}

bool nalloc_small_runtime_is_canonical(const nalloc_small_runtime *runtime) {
  nalloc_node_pool_components components;
  if (runtime == NULL || runtime->layout == NULL || runtime->pool == NULL ||
      runtime->density == NULL ||
      !nalloc_vm_backend_is_complete(runtime->backend) ||
      runtime->claim_attempt_budget == 0U ||
      runtime->claim_attempt_budget >
          NALLOC_CHUNK_CLAIM_DIRECTORY_ATTEMPT_MAX ||
      runtime->reserved != 0U ||
      runtime->layout->page_size != NALLOC_SIZE_CLASS_PAGE_BYTES ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components)) {
    return false;
  }
  if (runtime->large != NULL &&
      (!nalloc_large_runtime_is_canonical(runtime->large) ||
       runtime->large->layout != runtime->layout ||
       runtime->large->backend != runtime->backend)) {
    return false;
  }
  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    if (!nalloc_small_slab_density_policy_is_canonical(
            &runtime->density[value],
            nalloc_size_class_slot_count(
                nalloc_size_class_record_for(size_class)))) {
      return false;
    }
  }
  return true;
}

bool nalloc_thread_initialize(nalloc_thread *thread) {
  if (thread == NULL ||
      !nalloc_small_slab_active_table_initialize(&thread->active) ||
      !nalloc_large_active_initialize(&thread->large_active) ||
      !nalloc_owner_domain_initialize(&thread->domain)) {
    return false;
  }
  thread->medium_active = (nalloc_slab_cursor){0};
  thread->next_group = 0U;
  thread->next_local = 0U;
  thread->state = NALLOC_THREAD_INACTIVE;
  thread->reserved = 0U;
  return true;
}

static bool
nalloc_small_active_is_empty(const nalloc_small_slab_active_table *active) {
  if (active == NULL || active->policy_word != 0U) {
    return false;
  }
  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    if (!nalloc_active_ref_is_exhausted(active->by_class[value]) ||
        nalloc_page_id_is_valid(active->candidate_head[value])) {
      return false;
    }
  }
  return nalloc_active_ref_is_exhausted(
      active->by_class[NALLOC_SMALL_SLAB_ACTIVE_SENTINEL_CLASS]);
}

static bool nalloc_medium_active_is_empty(const nalloc_slab_cursor *active) {
  return active != NULL && active->available_slots == 0U;
}

static bool nalloc_large_active_is_empty(const nalloc_large_active *active) {
  return active != NULL && nalloc_active_ref_is_exhausted(active->container) &&
         nalloc_active_ref_is_exhausted(active->candidate_head) &&
         active->cursor.available_slots == 0U && active->live_count == 0U;
}

static bool
nalloc_thread_large_active_is_canonical(const nalloc_small_runtime *runtime,
                                        const nalloc_thread *thread) {
  if (nalloc_large_active_is_empty(&thread->large_active)) {
    return true;
  }
  return runtime->large != NULL && thread->state == NALLOC_THREAD_REGISTERED &&
         nalloc_large_active_is_canonical(
             runtime->large, thread->domain.arena.owner, &thread->large_active);
}

static bool
nalloc_medium_active_is_canonical(const nalloc_small_runtime *runtime,
                                  const nalloc_thread *thread) {
  if (nalloc_medium_active_is_empty(&thread->medium_active)) {
    return true;
  }
  if (!nalloc_page_id_is_valid(thread->medium_active.next_slot) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return false;
  }
  const nalloc_chunk_id chunk =
      nalloc_geometry_chunk_id(thread->medium_active.next_slot);
  const nalloc_page_id anchor =
      nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  uint8_t entry = 0U;
  nalloc_slab_plane_records records;
  return nalloc_page_arena_try_isolated_entry(&thread->domain.arena, chunk,
                                              &entry) &&
         nalloc_slab_plane_resolve(runtime->layout, anchor, &records) &&
         nalloc_owner_token_equal(records.head->owner,
                                  thread->domain.arena.owner) &&
         records.head->generation ==
             thread->domain.arena.entries[entry].generation &&
         records.head->slot_count <= NALLOC_CHUNK_PAGES &&
         thread->medium_active.next_slot.value >= anchor.value &&
         thread->medium_active.next_slot.value - anchor.value <=
             records.head->slot_count &&
         thread->medium_active.available_slots <=
             records.head->slot_count -
                 (thread->medium_active.next_slot.value - anchor.value) &&
         nalloc_slot_range_is_retained(runtime->layout,
                                       thread->medium_active.next_slot,
                                       thread->medium_active.available_slots) &&
         nalloc_page_arena_reserved_range_is_canonical(
             &thread->domain.arena, runtime->layout,
             thread->medium_active.next_slot,
             (uint16_t)thread->medium_active.available_slots) &&
         nalloc_geometry_chunk_id(anchor).value <
             runtime->layout->ordinary_chunk_count;
}

bool nalloc_thread_is_canonical(const nalloc_small_runtime *runtime,
                                const nalloc_thread *thread) {
  nalloc_node_pool_components components;
  if (!nalloc_small_runtime_is_canonical(runtime) || thread == NULL ||
      thread->reserved != 0U ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components) ||
      thread->next_group >= components.group_count ||
      thread->next_local >= NALLOC_CHUNK_CLAIM_CAPACITY ||
      !nalloc_small_slab_active_table_is_canonical(&thread->active,
                                                   runtime->layout) ||
      !nalloc_medium_active_is_canonical(runtime, thread) ||
      !nalloc_thread_large_active_is_canonical(runtime, thread) ||
      !nalloc_owner_domain_is_canonical(&thread->domain, runtime->pool,
                                        runtime->layout)) {
    return false;
  }
  if (thread->state == NALLOC_THREAD_INACTIVE) {
    return !nalloc_owner_domain_is_registered(&thread->domain) &&
           nalloc_small_active_is_empty(&thread->active) &&
           nalloc_medium_active_is_empty(&thread->medium_active) &&
           nalloc_large_active_is_empty(&thread->large_active);
  }
  return thread->state == NALLOC_THREAD_REGISTERED &&
         nalloc_owner_domain_is_registered(&thread->domain);
}

nalloc_small_result nalloc_thread_register(const nalloc_small_runtime *runtime,
                                           uint16_t start_slot,
                                           nalloc_thread *thread) {
  nalloc_node_pool_components components;
  if (!nalloc_thread_is_canonical(runtime, thread) ||
      thread->state != NALLOC_THREAD_INACTIVE ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components) ||
      start_slot >= components.slot_count) {
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  const nalloc_owner_domain_result registered = nalloc_owner_domain_register(
      runtime->pool, runtime->layout, start_slot, &thread->domain);
  if (registered != NALLOC_OWNER_DOMAIN_OK) {
    return nalloc_small_domain_result(registered);
  }
  thread->next_group = (uint32_t)start_slot % components.group_count;
  thread->next_local = (uint16_t)(start_slot % NALLOC_CHUNK_CLAIM_CAPACITY);
  thread->state = NALLOC_THREAD_REGISTERED;
  return nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK);
}

static void nalloc_small_advance_claim_cursor(
    nalloc_thread *thread, const nalloc_node_pool_components *components) {
  ++thread->next_local;
  if (thread->next_local == NALLOC_CHUNK_CLAIM_CAPACITY) {
    thread->next_local = 0U;
    thread->next_group = (thread->next_group + 1U) % components->group_count;
  }
}

static nalloc_small_slab_result nalloc_small_allocate_from_policy(
    const nalloc_small_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, const nalloc_small_slab_density_policy *policy,
    uint8_t start_entry, uintptr_t *address) {
  return nalloc_small_slab_active_allocate_transition(
      &thread->active, &thread->domain.arena, runtime->layout, runtime->backend,
      size_class, start_entry, policy, address);
}

static nalloc_small_result nalloc_small_allocate_refill_class(
    const nalloc_small_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, uintptr_t *address) {
  const nalloc_small_slab_density_policy policy =
      runtime->density[size_class.value];
  nalloc_small_slab_density_policy growth_policy = policy;
  growth_policy.allow_sparse_fallback = false;
  const uint8_t start_entry =
      thread->domain.arena.chunk_count == 0U ? 0U : thread->domain.arena.cursor;
  nalloc_small_slab_result allocated = nalloc_small_allocate_from_policy(
      runtime, thread, size_class, &growth_policy, start_entry, address);
  if (allocated.outcome != NALLOC_SMALL_SLAB_NO_CAPACITY) {
    return nalloc_small_from_slab_result(allocated);
  }

  nalloc_node_pool_components components;
  if (!nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components)) {
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  }
  if (thread->domain.arena.chunk_count < NALLOC_PAGE_ARENA_CHUNK_CAPACITY) {
    nalloc_chunk_id acquired = nalloc_chunk_id_invalid();
    const nalloc_page_arena_result refill = nalloc_page_arena_acquire_chunk(
        &thread->domain.arena, components.claim_directory,
        components.claim_groups, components.group_count, runtime->layout,
        runtime->backend, thread->next_group, thread->next_local,
        runtime->claim_attempt_budget, &acquired);
    nalloc_small_advance_claim_cursor(thread, &components);
    if (refill.outcome == NALLOC_PAGE_ARENA_OK) {
      const uint8_t acquired_entry =
          (uint8_t)(thread->domain.arena.chunk_count - UINT8_C(1));
      allocated = nalloc_small_allocate_from_policy(
          runtime, thread, size_class, &growth_policy, acquired_entry, address);
      return nalloc_small_from_slab_result(allocated);
    }
    if (refill.outcome == NALLOC_PAGE_ARENA_QUARANTINED ||
        refill.outcome == NALLOC_PAGE_ARENA_INVALID) {
      return nalloc_small_arena_result(refill);
    }
    if (!policy.allow_sparse_fallback) {
      return nalloc_small_arena_result(refill);
    }
    allocated = nalloc_small_allocate_from_policy(
        runtime, thread, size_class, &policy, start_entry, address);
    return allocated.outcome == NALLOC_SMALL_SLAB_NO_CAPACITY
               ? nalloc_small_arena_result(refill)
               : nalloc_small_from_slab_result(allocated);
  }

  allocated = nalloc_small_allocate_from_policy(runtime, thread, size_class,
                                                &policy, start_entry, address);
  if (allocated.outcome == NALLOC_SMALL_SLAB_NO_CAPACITY &&
      !nalloc_small_slab_active_poll_remote(
          &thread->active, &thread->domain.arena, runtime->layout,
          NALLOC_SMALL_SLAB_ACTIVE_REMOTE_CURSOR_CAPACITY)) {
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  }
  if (allocated.outcome == NALLOC_SMALL_SLAB_NO_CAPACITY) {
    allocated = nalloc_small_allocate_from_policy(
        runtime, thread, size_class, &policy, start_entry, address);
  }
  return nalloc_small_from_slab_result(allocated);
}

nalloc_small_result
nalloc_small_allocate_slow(const nalloc_small_runtime *runtime,
                           nalloc_thread *thread, size_t size,
                           uintptr_t *address) {
  const nalloc_class_id size_class = nalloc_size_class_map(size);
  if (address == NULL || !nalloc_thread_is_canonical(runtime, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  if (!nalloc_class_id_is_valid(size_class)) {
    return nalloc_small_result_make(NALLOC_SMALL_UNSUPPORTED_SIZE,
                                    NALLOC_VM_OK);
  }
  return nalloc_small_allocate_refill_class(runtime, thread, size_class,
                                            address);
}

nalloc_small_result
nalloc_small_allocate_transition(const nalloc_small_runtime *runtime,
                                 nalloc_thread *thread, size_t size,
                                 uintptr_t *address) {
  return nalloc_small_allocate_refill_class(
      runtime, thread, nalloc_size_class_map_small(size), address);
}

nalloc_small_result nalloc_small_allocate_class_transition(
    const nalloc_small_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, uintptr_t *address) {
  return nalloc_small_allocate_refill_class(runtime, thread, size_class,
                                            address);
}

void nalloc_small_deallocate_routed(nalloc_thread *thread,
                                    const nalloc_geometry_layout *layout,
                                    uintptr_t address) {
  const nalloc_page_id page =
      nalloc_geometry_page_id(&layout->geometry, address);
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&layout->geometry, page);
  // Descriptor publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_small_deallocate_described(thread, layout, address, page, descriptor);
}

bool nalloc_small_try_deallocate(const nalloc_small_runtime *runtime,
                                 nalloc_thread *thread, uintptr_t address) {
  return nalloc_thread_is_canonical(runtime, thread) &&
         thread->state == NALLOC_THREAD_REGISTERED &&
         (nalloc_small_slab_active_try_return_local(
              &thread->active, runtime->layout, thread->domain.arena.owner,
              address) ||
          nalloc_small_slab_try_return_remote(
              runtime->layout, thread->domain.arena.owner, address));
}

static nalloc_small_result
nalloc_small_preflight_close(const nalloc_small_runtime *runtime,
                             nalloc_thread *thread) {
  nalloc_page_arena *const arena = &thread->domain.arena;
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t remaining = runtime->layout->geometry.page_count - first;
    const uint16_t page_count = remaining < NALLOC_CHUNK_PAGES
                                    ? (uint16_t)remaining
                                    : (uint16_t)NALLOC_CHUNK_PAGES;
    for (uint16_t local = 0U; local < page_count; ++local) {
      nalloc_small_slab_snapshot snapshot;
      const nalloc_small_slab_probe_outcome outcome =
          nalloc_small_slab_try_snapshot(runtime->layout, arena->owner,
                                         nalloc_page_id_make(first + local),
                                         &snapshot);
      if (outcome == NALLOC_SMALL_SLAB_PROBE_OTHER_ALLOCATION) {
        return nalloc_small_result_make(NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK);
      }
      if (outcome == NALLOC_SMALL_SLAB_PROBE_INVALID) {
        return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
      }
      if (outcome == NALLOC_SMALL_SLAB_PROBE_READY) {
        nalloc_bitmap_drain_result drained;
        if (!nalloc_small_slab_try_drain_remote(runtime->layout, arena->owner,
                                                snapshot.size_class,
                                                snapshot.anchor, &drained) ||
            drained.overlap_with_local ||
            nalloc_small_slab_try_snapshot(runtime->layout, arena->owner,
                                           snapshot.anchor, &snapshot) !=
                NALLOC_SMALL_SLAB_PROBE_READY) {
          return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED,
                                          NALLOC_VM_OK);
        }
        const nalloc_size_class_record *const record =
            nalloc_size_class_record_for(snapshot.size_class);
        if (snapshot.available != nalloc_size_class_slot_count(record) ||
            snapshot.remote_pending != 0U) {
          return nalloc_small_result_make(NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK);
        }
      }
    }
  }
  return nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK);
}

static nalloc_small_result
nalloc_small_reconcile_medium_owner(const nalloc_small_runtime *runtime,
                                    nalloc_thread *thread) {
  const nalloc_medium_runtime medium = {
      runtime->layout, runtime->pool, runtime->backend,
      runtime->claim_attempt_budget, runtime->reserved};
  bool has_live = false;
  const nalloc_medium_result reconciled = nalloc_medium_reconcile_owner(
      &medium, &thread->domain, &thread->medium_active, &has_live);
  switch (reconciled.outcome) {
  case NALLOC_MEDIUM_OK:
    return nalloc_small_result_make(has_live ? NALLOC_SMALL_NOT_EMPTY
                                             : NALLOC_SMALL_OK,
                                    reconciled.operation_status);
  case NALLOC_MEDIUM_RETRYABLE:
    return nalloc_small_result_make(NALLOC_SMALL_RETRYABLE,
                                    reconciled.operation_status);
  case NALLOC_MEDIUM_QUARANTINED:
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED,
                                    reconciled.operation_status);
  default:
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    reconciled.operation_status);
  }
}

static nalloc_small_result
nalloc_small_reconcile_large_owner(const nalloc_small_runtime *runtime,
                                   nalloc_thread *thread) {
  if (runtime->large == NULL) {
    return nalloc_large_active_is_empty(&thread->large_active)
               ? nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK)
               : nalloc_small_result_make(NALLOC_SMALL_QUARANTINED,
                                          NALLOC_VM_OK);
  }
  bool has_live = false;
  const nalloc_large_result reconciled =
      nalloc_large_reconcile_owner(runtime->large, thread->domain.arena.owner,
                                   &thread->large_active, &has_live);
  switch (reconciled.outcome) {
  case NALLOC_LARGE_OK:
    return nalloc_small_result_make(has_live ? NALLOC_SMALL_NOT_EMPTY
                                             : NALLOC_SMALL_OK,
                                    reconciled.operation_status);
  case NALLOC_LARGE_RETRYABLE:
    return nalloc_small_result_make(NALLOC_SMALL_RETRYABLE,
                                    reconciled.operation_status);
  case NALLOC_LARGE_QUARANTINED:
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED,
                                    reconciled.operation_status);
  default:
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    reconciled.operation_status);
  }
}

static nalloc_small_result
nalloc_small_retire_slabs(const nalloc_small_runtime *runtime,
                          nalloc_thread *thread) {
  nalloc_page_arena *const arena = &thread->domain.arena;
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t remaining = runtime->layout->geometry.page_count - first;
    const uint16_t page_count = remaining < NALLOC_CHUNK_PAGES
                                    ? (uint16_t)remaining
                                    : (uint16_t)NALLOC_CHUNK_PAGES;
    for (uint16_t local = 0U; local < page_count; ++local) {
      nalloc_small_slab_snapshot snapshot;
      const nalloc_small_slab_probe_outcome outcome =
          nalloc_small_slab_try_snapshot(runtime->layout, arena->owner,
                                         nalloc_page_id_make(first + local),
                                         &snapshot);
      if (outcome == NALLOC_SMALL_SLAB_PROBE_INVALID ||
          outcome == NALLOC_SMALL_SLAB_PROBE_OTHER_ALLOCATION) {
        return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
      }
      if (outcome == NALLOC_SMALL_SLAB_PROBE_READY) {
        if (!nalloc_small_slab_active_retire_known_empty(
                &thread->active, arena, runtime->layout, snapshot.size_class,
                snapshot.anchor)) {
          return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED,
                                          NALLOC_VM_OK);
        }
      }
    }
  }
  if (!nalloc_small_slab_active_table_initialize(&thread->active)) {
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  }
  return nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK);
}

nalloc_small_result nalloc_thread_close(const nalloc_small_runtime *runtime,
                                        nalloc_thread *thread) {
  if (!nalloc_thread_is_canonical(runtime, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_small_result result =
      nalloc_small_reconcile_large_owner(runtime, thread);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }
  result = nalloc_small_reconcile_medium_owner(runtime, thread);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }
  result = nalloc_small_preflight_close(runtime, thread);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }
  result = nalloc_small_retire_slabs(runtime, thread);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }

  nalloc_node_pool_components components;
  if (!nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components)) {
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  }
  while (thread->domain.arena.chunk_count != 0U) {
    const uint8_t entry =
        (uint8_t)(thread->domain.arena.chunk_count - UINT8_C(1));
    result = nalloc_small_arena_result(nalloc_page_arena_retire_empty(
        &thread->domain.arena, entry, components.claim_directory,
        components.claim_groups, components.group_count, runtime->layout));
    if (result.outcome != NALLOC_SMALL_OK) {
      return result;
    }
  }

  const nalloc_owner_domain_result closed = nalloc_owner_domain_close(
      runtime->pool, runtime->layout, &thread->domain);
  result = nalloc_small_domain_result(closed);
  if ((result.outcome == NALLOC_SMALL_OK ||
       !nalloc_owner_domain_is_registered(&thread->domain)) &&
      !nalloc_thread_initialize(thread)) {
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  }
  return result;
}

static nalloc_small_result
nalloc_small_recovery_result(nalloc_owner_recovery_result result) {
  switch (result) {
  case NALLOC_OWNER_RECOVERY_OK:
  case NALLOC_OWNER_RECOVERY_UNSIGNALED:
    return nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK);
  case NALLOC_OWNER_RECOVERY_NONE:
    return nalloc_small_result_make(NALLOC_SMALL_UNAVAILABLE, NALLOC_VM_OK);
  case NALLOC_OWNER_RECOVERY_REJECTED:
  case NALLOC_OWNER_RECOVERY_STATE_MISMATCH:
  case NALLOC_OWNER_RECOVERY_METADATA_UNAVAILABLE:
    return nalloc_small_result_make(NALLOC_SMALL_RETRYABLE, NALLOC_VM_OK);
  case NALLOC_OWNER_RECOVERY_STRANDED:
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  default:
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
}

nalloc_small_result nalloc_thread_abandon(const nalloc_small_runtime *runtime,
                                          nalloc_thread *thread) {
  nalloc_node_pool_components components;
  if (!nalloc_thread_is_canonical(runtime, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components)) {
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  if (runtime->large != NULL) {
    bool has_live_large = false;
    const nalloc_large_result reconciled =
        nalloc_large_reconcile_owner(runtime->large, thread->domain.arena.owner,
                                     &thread->large_active, &has_live_large);
    if (reconciled.outcome != NALLOC_LARGE_OK) {
      return nalloc_small_result_make(reconciled.outcome ==
                                              NALLOC_LARGE_RETRYABLE
                                          ? NALLOC_SMALL_RETRYABLE
                                          : NALLOC_SMALL_QUARANTINED,
                                      reconciled.operation_status);
    }
    (void)has_live_large;
  }
  const nalloc_owner_recovery_result abandoned =
      nalloc_owner_recovery_abandon_range(
          components.abandoned, components.registry_records,
          components.first_slot, components.slot_count, &thread->domain.arena,
          runtime->layout, runtime->backend, thread->domain.arena.owner);
  const nalloc_small_result result = nalloc_small_recovery_result(abandoned);
  if (result.outcome == NALLOC_SMALL_OK && !nalloc_thread_initialize(thread)) {
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  }
  return result;
}

bool nalloc_small_reaper_initialize(nalloc_small_reaper *reaper) {
  if (reaper == NULL || !nalloc_owner_domain_initialize(&reaper->domain)) {
    return false;
  }
  reaper->state = NALLOC_SMALL_REAPER_INACTIVE;
  for (size_t index = 0U; index < sizeof(reaper->reserved); ++index) {
    reaper->reserved[index] = 0U;
  }
  return true;
}

static bool
nalloc_small_reaper_reserved_is_zero(const nalloc_small_reaper *reaper) {
  for (size_t index = 0U; index < sizeof(reaper->reserved); ++index) {
    if (reaper->reserved[index] != 0U) {
      return false;
    }
  }
  return true;
}

bool nalloc_small_reaper_is_canonical(const nalloc_small_runtime *runtime,
                                      const nalloc_small_reaper *reaper) {
  if (!nalloc_small_runtime_is_canonical(runtime) || reaper == NULL ||
      !nalloc_small_reaper_reserved_is_zero(reaper) ||
      !nalloc_owner_domain_is_canonical(&reaper->domain, runtime->pool,
                                        runtime->layout)) {
    return false;
  }
  if (reaper->state == NALLOC_SMALL_REAPER_INACTIVE) {
    return !nalloc_owner_domain_is_registered(&reaper->domain);
  }
  return reaper->state == NALLOC_SMALL_REAPER_CLAIMED &&
         nalloc_owner_domain_is_registered(&reaper->domain);
}

static nalloc_small_result
nalloc_small_reaper_scan_slabs(const nalloc_small_runtime *runtime,
                               nalloc_small_reaper *reaper, bool *has_live) {
  nalloc_page_arena *const arena = &reaper->domain.arena;
  bool live = false;
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t remaining = runtime->layout->geometry.page_count - first;
    const uint16_t page_count = remaining < NALLOC_CHUNK_PAGES
                                    ? (uint16_t)remaining
                                    : (uint16_t)NALLOC_CHUNK_PAGES;
    for (uint16_t local = 0U; local < page_count; ++local) {
      nalloc_small_slab_snapshot snapshot;
      nalloc_small_slab_probe_outcome outcome = nalloc_small_slab_try_snapshot(
          runtime->layout, arena->owner, nalloc_page_id_make(first + local),
          &snapshot);
      if (outcome == NALLOC_SMALL_SLAB_PROBE_NOT_TARGET) {
        continue;
      }
      if (outcome == NALLOC_SMALL_SLAB_PROBE_OTHER_ALLOCATION) {
        continue;
      }
      if (outcome != NALLOC_SMALL_SLAB_PROBE_READY) {
        return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
      }
      nalloc_bitmap_drain_result drained;
      if (!nalloc_small_slab_try_drain_remote(runtime->layout, arena->owner,
                                              snapshot.size_class,
                                              snapshot.anchor, &drained) ||
          drained.overlap_with_local) {
        return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
      }
      outcome = nalloc_small_slab_try_snapshot(runtime->layout, arena->owner,
                                               snapshot.anchor, &snapshot);
      if (outcome != NALLOC_SMALL_SLAB_PROBE_READY) {
        return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
      }
      const nalloc_size_class_record *const record =
          nalloc_size_class_record_for(snapshot.size_class);
      if (snapshot.available != nalloc_size_class_slot_count(record) ||
          snapshot.remote_pending != 0U) {
        live = true;
        continue;
      }
      if (!nalloc_small_slab_retire_empty(
              arena, runtime->layout, snapshot.size_class, snapshot.anchor)) {
        return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
      }
    }
  }
  *has_live = live;
  return nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK);
}

static nalloc_small_result
nalloc_small_reaper_quarantine(const nalloc_geometry_layout *layout,
                               nalloc_owner_token token) {
  nalloc_owner_registry_record *record = NULL;
  nalloc_owner_registry_snapshot snapshot;
  if (!nalloc_registry_plane_resolve_token(layout, token, &record) ||
      !nalloc_owner_registry_snapshot_read(record, &snapshot) ||
      !nalloc_owner_token_equal(snapshot.token, token)) {
    return nalloc_small_result_make(NALLOC_SMALL_INVALID, NALLOC_VM_OK);
  }
  if (snapshot.state == NALLOC_OWNER_REGISTRY_QUARANTINED) {
    return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
  }
  return nalloc_small_result_make(nalloc_owner_registry_quarantine_active(
                                      record, token) == NALLOC_OWNER_REGISTRY_OK
                                      ? NALLOC_SMALL_QUARANTINED
                                      : NALLOC_SMALL_INVALID,
                                  NALLOC_VM_OK);
}

static nalloc_small_result
nalloc_small_reaper_reconcile_medium(const nalloc_small_runtime *runtime,
                                     nalloc_small_reaper *reaper,
                                     bool *has_live) {
  const nalloc_medium_runtime medium = {
      runtime->layout, runtime->pool, runtime->backend,
      runtime->claim_attempt_budget, runtime->reserved};
  const nalloc_medium_result reconciled =
      nalloc_medium_reconcile_abandoned(&medium, &reaper->domain, has_live);
  switch (reconciled.outcome) {
  case NALLOC_MEDIUM_OK:
    return nalloc_small_result_make(NALLOC_SMALL_OK,
                                    reconciled.operation_status);
  case NALLOC_MEDIUM_RETRYABLE:
    return nalloc_small_result_make(NALLOC_SMALL_RETRYABLE,
                                    reconciled.operation_status);
  case NALLOC_MEDIUM_QUARANTINED:
    return nalloc_small_reaper_quarantine(runtime->layout,
                                          reaper->domain.arena.owner);
  default:
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    reconciled.operation_status);
  }
}

static nalloc_small_result
nalloc_small_reaper_reconcile_large(const nalloc_small_runtime *runtime,
                                    nalloc_small_reaper *reaper,
                                    bool *has_live) {
  if (runtime->large == NULL) {
    *has_live = false;
    return nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK);
  }
  nalloc_large_active active;
  if (!nalloc_large_active_initialize(&active)) {
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  const nalloc_large_result reconciled = nalloc_large_reconcile_owner(
      runtime->large, reaper->domain.arena.owner, &active, has_live);
  switch (reconciled.outcome) {
  case NALLOC_LARGE_OK:
    return nalloc_small_result_make(NALLOC_SMALL_OK,
                                    reconciled.operation_status);
  case NALLOC_LARGE_RETRYABLE:
    return nalloc_small_result_make(NALLOC_SMALL_RETRYABLE,
                                    reconciled.operation_status);
  case NALLOC_LARGE_QUARANTINED:
    return nalloc_small_reaper_quarantine(runtime->layout,
                                          reaper->domain.arena.owner);
  default:
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    reconciled.operation_status);
  }
}

static nalloc_small_result nalloc_small_reaper_release_chunks(
    const nalloc_small_runtime *runtime, nalloc_small_reaper *reaper,
    const nalloc_node_pool_components *components) {
  while (reaper->domain.arena.chunk_count != 0U) {
    const uint8_t entry =
        (uint8_t)(reaper->domain.arena.chunk_count - UINT8_C(1));
    const nalloc_small_result result =
        nalloc_small_arena_result(nalloc_page_arena_retire_empty(
            &reaper->domain.arena, entry, components->claim_directory,
            components->claim_groups, components->group_count,
            runtime->layout));
    if (result.outcome != NALLOC_SMALL_OK) {
      return result;
    }
  }
  return nalloc_small_result_make(NALLOC_SMALL_OK, NALLOC_VM_OK);
}

nalloc_small_result
nalloc_small_reaper_try_reclaim(const nalloc_small_runtime *runtime,
                                nalloc_small_reaper *reaper,
                                uint8_t start_group, uint8_t group_budget) {
  nalloc_node_pool_components components;
  if (!nalloc_small_reaper_is_canonical(runtime, reaper) ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components)) {
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }
  const uint8_t abandoned_group_count =
      (uint8_t)((components.slot_count + NALLOC_ABANDONED_SET_GROUP_BITS -
                 UINT16_C(1)) /
                NALLOC_ABANDONED_SET_GROUP_BITS);
  if (start_group >= abandoned_group_count || group_budget == 0U ||
      group_budget > abandoned_group_count) {
    return nalloc_small_result_make(NALLOC_SMALL_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT);
  }

  if (reaper->state == NALLOC_SMALL_REAPER_INACTIVE) {
    nalloc_owner_token token = nalloc_owner_token_invalid();
    const nalloc_owner_recovery_result adopted =
        nalloc_owner_recovery_try_adopt_range(
            components.abandoned, components.registry_records,
            components.first_slot, components.slot_count, runtime->layout,
            start_group, group_budget, &reaper->domain.arena, &token);
    const nalloc_small_result result = nalloc_small_recovery_result(adopted);
    if (result.outcome != NALLOC_SMALL_OK) {
      return result;
    }
    if (!nalloc_owner_token_equal(token, reaper->domain.arena.owner)) {
      return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
    }
    reaper->state = NALLOC_SMALL_REAPER_CLAIMED;
  }

  bool has_live = false;
  nalloc_small_result result =
      nalloc_small_reaper_scan_slabs(runtime, reaper, &has_live);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result.outcome == NALLOC_SMALL_QUARANTINED
               ? nalloc_small_reaper_quarantine(runtime->layout,
                                                reaper->domain.arena.owner)
               : result;
  }
  bool has_live_medium = false;
  result =
      nalloc_small_reaper_reconcile_medium(runtime, reaper, &has_live_medium);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }
  has_live = has_live || has_live_medium;
  bool has_live_large = false;
  result =
      nalloc_small_reaper_reconcile_large(runtime, reaper, &has_live_large);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }
  has_live = has_live || has_live_large;
  if (has_live) {
    const nalloc_owner_recovery_result abandoned =
        nalloc_owner_recovery_abandon_range(
            components.abandoned, components.registry_records,
            components.first_slot, components.slot_count, &reaper->domain.arena,
            runtime->layout, runtime->backend, reaper->domain.arena.owner);
    result = nalloc_small_recovery_result(abandoned);
    if (result.outcome != NALLOC_SMALL_OK) {
      return result;
    }
    if (!nalloc_small_reaper_initialize(reaper)) {
      return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
    }
    return nalloc_small_result_make(NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK);
  }

  result = nalloc_small_reaper_release_chunks(runtime, reaper, &components);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }
  result = nalloc_small_domain_result(nalloc_owner_domain_close(
      runtime->pool, runtime->layout, &reaper->domain));
  if (result.outcome == NALLOC_SMALL_OK ||
      !nalloc_owner_domain_is_registered(&reaper->domain)) {
    if (!nalloc_small_reaper_initialize(reaper)) {
      return nalloc_small_result_make(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
    }
  }
  return result;
}
