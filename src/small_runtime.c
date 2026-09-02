#include "nalloc/internal/small_runtime.h"

#include "nalloc/internal/owner_recovery.h"
#include "nalloc/internal/registry_plane.h"

/* A named packing point lets Clang fold repeated two-byte return sequences. */
static nalloc_small_result
nalloc_small_pack(nalloc_small_outcome outcome,
                  nalloc_vm_status operation_status) {
  return (nalloc_small_result){outcome, operation_status};
}

_Static_assert(NALLOC_SMALL_SLAB_OK == NALLOC_SMALL_OK &&
                   NALLOC_SMALL_SLAB_NO_CAPACITY + UINT8_C(1) ==
                       NALLOC_SMALL_UNAVAILABLE &&
                   NALLOC_SMALL_SLAB_SKIPPED == NALLOC_SMALL_UNAVAILABLE &&
                   NALLOC_SMALL_SLAB_RETRYABLE == NALLOC_SMALL_RETRYABLE &&
                   NALLOC_SMALL_SLAB_QUARANTINED == NALLOC_SMALL_QUARANTINED &&
                   NALLOC_SMALL_SLAB_FAILED == NALLOC_SMALL_FAILED &&
                   NALLOC_SMALL_SLAB_INVALID + UINT8_C(1) ==
                       NALLOC_SMALL_INVALID,
               "slab outcomes require only no-capacity and invalid promotion");

static nalloc_small_result
nalloc_small_from_slab_result(nalloc_small_slab_result result) {
  const uint8_t promote =
      (uint8_t)(result.outcome == NALLOC_SMALL_SLAB_NO_CAPACITY ||
                result.outcome == NALLOC_SMALL_SLAB_INVALID);
  return (nalloc_small_result){
      (nalloc_small_outcome)(result.outcome + promote),
      result.operation_status,
  };
}

static nalloc_small_result
nalloc_small_arena_result(nalloc_page_arena_result result) {
  static const nalloc_small_outcome outcomes[] = {
      NALLOC_SMALL_OK,          NALLOC_SMALL_UNAVAILABLE,
      NALLOC_SMALL_UNAVAILABLE, NALLOC_SMALL_UNAVAILABLE,
      NALLOC_SMALL_RETRYABLE,   NALLOC_SMALL_QUARANTINED,
      NALLOC_SMALL_INVALID,
  };
  _Static_assert(sizeof(outcomes) == NALLOC_PAGE_ARENA_INVALID + UINT8_C(1),
                 "arena outcome table covers every internal result");
  return (nalloc_small_result){outcomes[result.outcome],
                               result.operation_status};
}

static nalloc_small_result
nalloc_small_domain_result(nalloc_owner_domain_result result) {
  static const nalloc_small_result outcomes[] = {
      {NALLOC_SMALL_OK, NALLOC_VM_OK},
      {NALLOC_SMALL_UNAVAILABLE, NALLOC_VM_OK},
      {NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK},
      {NALLOC_SMALL_INVALID, NALLOC_VM_INVALID_ARGUMENT},
      {NALLOC_SMALL_INVALID, NALLOC_VM_INVALID_ARGUMENT},
      {NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK},
      {NALLOC_SMALL_INVALID, NALLOC_VM_INVALID_ARGUMENT},
  };
  _Static_assert(sizeof(outcomes) ==
                     sizeof(nalloc_small_result) *
                         (NALLOC_OWNER_DOMAIN_INVALID + UINT8_C(1)),
                 "domain outcome table covers every internal result");
  return outcomes[result];
}

bool nalloc_small_runtime_is_canonical(const nalloc_small_runtime *runtime) {
  nalloc_node_pool_components components;
  if (runtime == NULL || runtime->layout == NULL || runtime->pool == NULL ||
      runtime->maintenance == NULL || runtime->density == NULL ||
      !nalloc_vm_backend_is_complete(runtime->backend) ||
      runtime->claim_attempt_budget == 0U ||
      runtime->claim_attempt_budget >
          NALLOC_CHUNK_CLAIM_DIRECTORY_ATTEMPT_MAX ||
      runtime->reserved != 0U ||
      runtime->layout->page_size != NALLOC_SIZE_CLASS_PAGE_BYTES ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components) ||
      runtime->maintenance != components.maintenance) {
    return false;
  }
  if (runtime->page_slots == NULL ||
      !nalloc_page_slot_runtime_is_canonical(runtime->page_slots) ||
      runtime->page_slots->layout != runtime->layout ||
      runtime->page_slots->backend != runtime->backend) {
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
  if (thread == NULL || !nalloc_small_slabs_initialize(&thread->small) ||
      !nalloc_page_slot_cursor_initialize(&thread->page_slots) ||
      !nalloc_owner_domain_initialize(&thread->domain)) {
    return false;
  }
  thread->next_group = 0U;
  thread->next_local = 0U;
  thread->state = NALLOC_THREAD_INACTIVE;
  thread->reserved = 0U;
  return true;
}

static bool nalloc_small_slabs_are_empty(const nalloc_small_slabs *table) {
  if (table == NULL || table->policy_word != 0U) {
    return false;
  }
  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    if (!nalloc_slab_ref_is_exhausted(table->slab[value]) ||
        !nalloc_small_slabs_reuse_queue_is_empty(table,
                                                 nalloc_class_id_make(value))) {
      return false;
    }
  }
  return nalloc_slab_ref_is_exhausted(
      table->slab[NALLOC_SMALL_SLABS_SENTINEL_CLASS]);
}

static bool
nalloc_page_slot_cursor_is_empty(const nalloc_page_slot_cursor *cursor) {
  return cursor != NULL && nalloc_slab_ref_is_exhausted(cursor->container) &&
         nalloc_slab_ref_is_exhausted(cursor->reuse_head) &&
         nalloc_slab_ref_is_exhausted(cursor->reuse_tail) &&
         cursor->cursor.available_slots == 0U &&
         cursor->local_return_count == 0U;
}

static bool
nalloc_thread_page_slots_is_canonical(const nalloc_small_runtime *runtime,
                                      const nalloc_thread *thread) {
  if (nalloc_page_slot_cursor_is_empty(&thread->page_slots)) {
    return true;
  }
  return runtime->page_slots != NULL &&
         thread->state == NALLOC_THREAD_REGISTERED &&
         nalloc_page_slot_cursor_is_canonical(runtime->page_slots,
                                              thread->domain.arena.owner,
                                              &thread->page_slots);
}

bool nalloc_thread_is_canonical(const nalloc_small_runtime *runtime,
                                const nalloc_thread *thread) {
  nalloc_node_pool_components components;
  if (!nalloc_small_runtime_is_canonical(runtime) || thread == NULL ||
      thread->reserved != 0U ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components) ||
      thread->next_group >= components.group_count ||
      thread->next_local >= NALLOC_CHUNK_CLAIM_CAPACITY ||
      !nalloc_small_slabs_is_canonical(&thread->small, runtime->layout) ||
      !nalloc_thread_page_slots_is_canonical(runtime, thread) ||
      !nalloc_owner_domain_is_canonical(&thread->domain, runtime->pool,
                                        runtime->layout)) {
    return false;
  }
  if (thread->state == NALLOC_THREAD_INACTIVE) {
    return !nalloc_owner_domain_is_registered(&thread->domain) &&
           nalloc_small_slabs_are_empty(&thread->small) &&
           nalloc_page_slot_cursor_is_empty(&thread->page_slots);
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
    return nalloc_small_pack(NALLOC_SMALL_INVALID, NALLOC_VM_INVALID_ARGUMENT);
  }
  const nalloc_owner_domain_result registered = nalloc_owner_domain_register(
      runtime->pool, runtime->layout, start_slot, &thread->domain);
  if (registered != NALLOC_OWNER_DOMAIN_OK) {
    return nalloc_small_domain_result(registered);
  }
  thread->next_group = (uint32_t)start_slot % components.group_count;
  thread->next_local = (uint16_t)(start_slot % NALLOC_CHUNK_CLAIM_CAPACITY);
  thread->state = NALLOC_THREAD_REGISTERED;
  return nalloc_small_pack(NALLOC_SMALL_OK, NALLOC_VM_OK);
}

static nalloc_small_result nalloc_small_allocate_shared_slab(
    const nalloc_small_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, uintptr_t *address) {
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  const uint16_t slab_pages = record->slab_pages;
  nalloc_page_id anchor = nalloc_page_id_invalid();
  const nalloc_page_slot_status reserved = nalloc_page_slot_reserve_slab(
      runtime->page_slots, thread->domain.arena.owner, &thread->page_slots,
      slab_pages, &anchor);
  if (reserved.outcome != NALLOC_PAGE_SLOT_OK) {
    return nalloc_small_pack(reserved.outcome == NALLOC_PAGE_SLOT_RETRYABLE
                                 ? NALLOC_SMALL_RETRYABLE
                             : reserved.outcome == NALLOC_PAGE_SLOT_QUARANTINED
                                 ? NALLOC_SMALL_QUARANTINED
                                 : NALLOC_SMALL_UNAVAILABLE,
                             reserved.operation_status);
  }
  const nalloc_small_slab_result created = nalloc_small_slab_create_reserved(
      runtime->layout, runtime->backend, thread->domain.arena.owner, size_class,
      anchor);
  if (created.outcome != NALLOC_SMALL_SLAB_OK) {
    if (created.outcome == NALLOC_SMALL_SLAB_SKIPPED ||
        created.outcome == NALLOC_SMALL_SLAB_RETRYABLE ||
        created.outcome == NALLOC_SMALL_SLAB_INVALID) {
      if (!nalloc_page_slot_return_slab(runtime->page_slots, anchor,
                                        slab_pages)) {
        return nalloc_small_pack(NALLOC_SMALL_QUARANTINED,
                                 created.operation_status);
      }
    }
    return nalloc_small_from_slab_result(created);
  }
  return nalloc_small_from_slab_result(nalloc_small_slabs_install_created(
      &thread->small, &thread->domain.arena, runtime->layout, size_class,
      anchor, address));
}

nalloc_small_result nalloc_small_allocate_class_transition(
    const nalloc_small_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, uintptr_t *address) {
  const nalloc_small_slab_density_policy policy =
      runtime->density[size_class.value];
  nalloc_small_slab_density_policy growth_policy = policy;
  growth_policy.allow_sparse_fallback = false;
  const nalloc_small_slab_result allocated =
      nalloc_small_slabs_reuse_transition(&thread->small, &thread->domain.arena,
                                          runtime->layout, size_class,
                                          &growth_policy, address);
  if (allocated.outcome != NALLOC_SMALL_SLAB_NO_CAPACITY) {
    return nalloc_small_from_slab_result(allocated);
  }
  if (!nalloc_page_id_is_valid(
          nalloc_small_slabs_page(&thread->small, size_class)) &&
      nalloc_small_slabs_has_shared(&thread->small)) {
    const nalloc_small_slab_outcome released =
        nalloc_small_slabs_release_one_empty(
            &thread->small, &thread->domain.arena, runtime->layout);
    if (released != NALLOC_SMALL_SLAB_OK &&
        released != NALLOC_SMALL_SLAB_NO_CAPACITY) {
      return nalloc_small_pack(NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK);
    }
  }
  return nalloc_small_allocate_shared_slab(runtime, thread, size_class,
                                           address);
}

nalloc_small_result nalloc_small_allocate_class_exhausted(
    const nalloc_small_runtime *runtime, nalloc_thread *thread,
    nalloc_class_id size_class, uintptr_t *address) {
  nalloc_small_slab_density_policy policy = runtime->density[size_class.value];
  policy.allow_sparse_fallback = false;
  const nalloc_small_slab_result allocated =
      nalloc_small_slabs_exhausted_transition(
          &thread->small, &thread->domain.arena, runtime->layout, size_class,
          &policy, address);
  if (allocated.outcome != NALLOC_SMALL_SLAB_NO_CAPACITY) {
    return nalloc_small_from_slab_result(allocated);
  }
  return nalloc_small_allocate_shared_slab(runtime, thread, size_class,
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
         (nalloc_small_slabs_try_return_local(&thread->small, runtime->layout,
                                              thread->domain.arena.owner,
                                              address) ||
          nalloc_small_slab_try_return_remote(
              runtime->layout, thread->domain.arena.owner, address));
}

static nalloc_small_result
nalloc_small_preflight_close(const nalloc_small_runtime *runtime,
                             nalloc_thread *thread) {
  bool live = false;
  if (!nalloc_small_slabs_check_live(&thread->small, &thread->domain.arena,
                                     runtime->layout, &live)) {
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
  }
  if (live) {
    return (nalloc_small_result){NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK};
  }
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
        return (nalloc_small_result){NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK};
      }
      if (outcome == NALLOC_SMALL_SLAB_PROBE_INVALID) {
        return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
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
          return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
        }
        const nalloc_size_class_record *const record =
            nalloc_size_class_record_for(snapshot.size_class);
        if (snapshot.available != nalloc_size_class_slot_count(record) ||
            snapshot.remote_pending != 0U) {
          return (nalloc_small_result){NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK};
        }
      }
    }
  }
  return (nalloc_small_result){NALLOC_SMALL_OK, NALLOC_VM_OK};
}

static nalloc_small_result nalloc_small_reconcile_page_slots(
    const nalloc_small_runtime *runtime, nalloc_owner_token owner,
    nalloc_page_slot_cursor *page_slots, bool *has_live) {
  if (runtime->page_slots == NULL) {
    if (!nalloc_page_slot_cursor_is_empty(page_slots)) {
      return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
    }
    *has_live = false;
    return (nalloc_small_result){NALLOC_SMALL_OK, NALLOC_VM_OK};
  }
  bool live = false;
  const nalloc_page_slot_status reconciled = nalloc_page_slot_reconcile_owner(
      runtime->page_slots, owner, page_slots, &live);
  switch (reconciled.outcome) {
  case NALLOC_PAGE_SLOT_OK:
    *has_live = live;
    return (nalloc_small_result){NALLOC_SMALL_OK, reconciled.operation_status};
  case NALLOC_PAGE_SLOT_RETRYABLE:
    return (nalloc_small_result){NALLOC_SMALL_RETRYABLE,
                                 reconciled.operation_status};
  case NALLOC_PAGE_SLOT_QUARANTINED:
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED,
                                 reconciled.operation_status};
  default:
    return (nalloc_small_result){NALLOC_SMALL_INVALID,
                                 reconciled.operation_status};
  }
}

nalloc_small_result
nalloc_thread_retire_empty(const nalloc_small_runtime *runtime,
                           nalloc_thread *thread) {
  if (!nalloc_small_slabs_retire_empty_pass(
          &thread->small, &thread->domain.arena, runtime->layout)) {
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
  }
  bool has_live_page_slots = false;
  nalloc_small_result result = nalloc_small_reconcile_page_slots(
      runtime, thread->domain.arena.owner, &thread->page_slots,
      &has_live_page_slots);
  (void)has_live_page_slots;
  return result;
}

nalloc_small_result nalloc_thread_close(const nalloc_small_runtime *runtime,
                                        nalloc_thread *thread) {
  if (!nalloc_thread_is_canonical(runtime, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return (nalloc_small_result){NALLOC_SMALL_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  nalloc_small_result result = nalloc_small_preflight_close(runtime, thread);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }
  if (!nalloc_small_slabs_retire_empty_pass(
          &thread->small, &thread->domain.arena, runtime->layout)) {
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
  }
  bool has_live_page_slots = false;
  result = nalloc_small_reconcile_page_slots(
      runtime, thread->domain.arena.owner, &thread->page_slots,
      &has_live_page_slots);
  if (result.outcome != NALLOC_SMALL_OK || has_live_page_slots) {
    if (result.outcome == NALLOC_SMALL_OK) {
      result.outcome = NALLOC_SMALL_NOT_EMPTY;
    }
    return result;
  }

  nalloc_node_pool_components components;
  if (!nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components)) {
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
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
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
  }
  return result;
}

static nalloc_small_result
nalloc_small_recovery_result(nalloc_owner_recovery_result result) {
  switch (result) {
  case NALLOC_OWNER_RECOVERY_OK:
  case NALLOC_OWNER_RECOVERY_UNSIGNALED:
    return (nalloc_small_result){NALLOC_SMALL_OK, NALLOC_VM_OK};
  case NALLOC_OWNER_RECOVERY_NONE:
    return (nalloc_small_result){NALLOC_SMALL_UNAVAILABLE, NALLOC_VM_OK};
  case NALLOC_OWNER_RECOVERY_REJECTED:
  case NALLOC_OWNER_RECOVERY_STATE_MISMATCH:
  case NALLOC_OWNER_RECOVERY_METADATA_UNAVAILABLE:
    return (nalloc_small_result){NALLOC_SMALL_RETRYABLE, NALLOC_VM_OK};
  case NALLOC_OWNER_RECOVERY_STRANDED:
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
  default:
    return (nalloc_small_result){NALLOC_SMALL_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
}

nalloc_small_result nalloc_thread_abandon(const nalloc_small_runtime *runtime,
                                          nalloc_thread *thread) {
  nalloc_node_pool_components components;
  if (!nalloc_thread_is_canonical(runtime, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components)) {
    return (nalloc_small_result){NALLOC_SMALL_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  if (runtime->page_slots != NULL) {
    if (!nalloc_small_slabs_retire_empty_pass(
            &thread->small, &thread->domain.arena, runtime->layout)) {
      return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
    }
    bool has_live_page_slots = false;
    const nalloc_small_result reconciled = nalloc_small_reconcile_page_slots(
        runtime, thread->domain.arena.owner, &thread->page_slots,
        &has_live_page_slots);
    if (reconciled.outcome != NALLOC_SMALL_OK) {
      return reconciled;
    }
    (void)has_live_page_slots;
  }
  const nalloc_owner_recovery_result abandoned =
      nalloc_owner_recovery_abandon_range(
          components.abandoned, components.registry_records,
          components.first_slot, components.slot_count, &thread->domain.arena,
          runtime->layout, runtime->backend, thread->domain.arena.owner);
  const nalloc_small_result result = nalloc_small_recovery_result(abandoned);
  if (result.outcome == NALLOC_SMALL_OK && !nalloc_thread_initialize(thread)) {
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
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
        return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
      }
      nalloc_bitmap_drain_result drained;
      if (!nalloc_small_slab_try_drain_remote(runtime->layout, arena->owner,
                                              snapshot.size_class,
                                              snapshot.anchor, &drained) ||
          drained.overlap_with_local) {
        return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
      }
      outcome = nalloc_small_slab_try_snapshot(runtime->layout, arena->owner,
                                               snapshot.anchor, &snapshot);
      if (outcome != NALLOC_SMALL_SLAB_PROBE_READY) {
        return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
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
        return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
      }
    }
  }
  *has_live = live;
  return (nalloc_small_result){NALLOC_SMALL_OK, NALLOC_VM_OK};
}

static nalloc_small_result
nalloc_small_reaper_quarantine(const nalloc_geometry_layout *layout,
                               nalloc_owner_token token) {
  nalloc_owner_registry_record *record = NULL;
  nalloc_owner_registry_snapshot snapshot;
  if (!nalloc_registry_plane_resolve_token(layout, token, &record) ||
      !nalloc_owner_registry_snapshot_read(record, &snapshot) ||
      !nalloc_owner_token_equal(snapshot.token, token)) {
    return (nalloc_small_result){NALLOC_SMALL_INVALID, NALLOC_VM_OK};
  }
  if (snapshot.state == NALLOC_OWNER_REGISTRY_QUARANTINED) {
    return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
  }
  return (nalloc_small_result){nalloc_owner_registry_quarantine_active(
                                   record, token) == NALLOC_OWNER_REGISTRY_OK
                                   ? NALLOC_SMALL_QUARANTINED
                                   : NALLOC_SMALL_INVALID,
                               NALLOC_VM_OK};
}

static nalloc_small_result
nalloc_small_reaper_reconcile_page_slots(const nalloc_small_runtime *runtime,
                                         nalloc_small_reaper *reaper,
                                         bool *has_live) {
  if (runtime->page_slots == NULL) {
    *has_live = false;
    return (nalloc_small_result){NALLOC_SMALL_OK, NALLOC_VM_OK};
  }
  const nalloc_page_slot_status reconciled =
      nalloc_page_slot_reconcile_abandoned(
          runtime->page_slots, reaper->domain.arena.owner, has_live);
  if (reconciled.outcome == NALLOC_PAGE_SLOT_QUARANTINED) {
    return nalloc_small_reaper_quarantine(runtime->layout,
                                          reaper->domain.arena.owner);
  }
  switch (reconciled.outcome) {
  case NALLOC_PAGE_SLOT_OK:
    return (nalloc_small_result){NALLOC_SMALL_OK, reconciled.operation_status};
  case NALLOC_PAGE_SLOT_RETRYABLE:
    return (nalloc_small_result){NALLOC_SMALL_RETRYABLE,
                                 reconciled.operation_status};
  default:
    return (nalloc_small_result){NALLOC_SMALL_INVALID,
                                 reconciled.operation_status};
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
  return (nalloc_small_result){NALLOC_SMALL_OK, NALLOC_VM_OK};
}

nalloc_small_result
nalloc_small_reaper_try_reclaim(const nalloc_small_runtime *runtime,
                                nalloc_small_reaper *reaper,
                                uint8_t start_group, uint8_t group_budget) {
  nalloc_node_pool_components components;
  if (!nalloc_small_reaper_is_canonical(runtime, reaper) ||
      !nalloc_node_pool_resolve(runtime->pool, runtime->layout, &components)) {
    return (nalloc_small_result){NALLOC_SMALL_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
  }
  const uint8_t abandoned_group_count =
      (uint8_t)((components.slot_count + NALLOC_ABANDONED_SET_GROUP_BITS -
                 UINT16_C(1)) /
                NALLOC_ABANDONED_SET_GROUP_BITS);
  if (start_group >= abandoned_group_count || group_budget == 0U ||
      group_budget > abandoned_group_count) {
    return (nalloc_small_result){NALLOC_SMALL_INVALID,
                                 NALLOC_VM_INVALID_ARGUMENT};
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
      return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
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
  bool has_live_page_slots = false;
  result = nalloc_small_reaper_reconcile_page_slots(runtime, reaper,
                                                    &has_live_page_slots);
  if (result.outcome != NALLOC_SMALL_OK) {
    return result;
  }
  has_live = has_live || has_live_page_slots;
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
      return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
    }
    return (nalloc_small_result){NALLOC_SMALL_NOT_EMPTY, NALLOC_VM_OK};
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
      return (nalloc_small_result){NALLOC_SMALL_QUARANTINED, NALLOC_VM_OK};
    }
  }
  return result;
}
