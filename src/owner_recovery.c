#include "nalloc/internal/owner_recovery.h"

#include "nalloc/internal/manifest_plane.h"
#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/returned_run.h"
#include "nalloc/internal/run_plane.h"

static nalloc_owner_recovery_result
nalloc_owner_recovery_registry_result(nalloc_owner_registry_result result) {
  return result == NALLOC_OWNER_REGISTRY_INVALID
             ? NALLOC_OWNER_RECOVERY_INVALID
             : NALLOC_OWNER_RECOVERY_STATE_MISMATCH;
}

static bool nalloc_owner_recovery_token_slot(nalloc_owner_token token,
                                             uint16_t first_slot,
                                             uint16_t record_count,
                                             uint16_t *slot,
                                             uint16_t *local_slot) {
  uint32_t generation = 0U;
  if (slot == NULL || local_slot == NULL || record_count == 0U ||
      first_slot >= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      record_count > NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - first_slot ||
      !nalloc_owner_registry_token_decode(token, slot, &generation) ||
      *slot < first_slot || *slot - first_slot >= record_count) {
    return false;
  }
  *local_slot = (uint16_t)(*slot - first_slot);
  return true;
}

static bool
nalloc_owner_recovery_metadata_is_ready(const nalloc_page_arena *arena,
                                        const nalloc_geometry_layout *layout) {
  for (uint8_t index = 0U; index < arena->chunk_count; ++index) {
    const nalloc_chunk_id chunk = arena->entries[index].chunk;
    uintptr_t lifecycle_address = 0U;
    uintptr_t chunk_address = 0U;
    if (!nalloc_geometry_layout_lifecycle_record_checked(layout, chunk,
                                                         &lifecycle_address) ||
        !nalloc_geometry_layout_chunk_record_checked(layout, chunk,
                                                     &chunk_address) ||
        !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
                                       lifecycle_address) ||
        !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_CHUNK,
                                       chunk_address)) {
      return false;
    }
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << index)) != 0U) {
      nalloc_page_id first_page = nalloc_page_id_invalid();
      uintptr_t descriptor_address = 0U;
      if (!nalloc_geometry_chunk_first_page_checked(&layout->geometry, chunk,
                                                    &first_page) ||
          !nalloc_geometry_descriptor_checked(&layout->geometry, first_page,
                                              &descriptor_address) ||
          !nalloc_metadata_page_is_ready(
              layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR, descriptor_address)) {
        return false;
      }
    }
  }
  return true;
}

static bool nalloc_owner_recovery_transition_until_stable(
    nalloc_owner_registry_record *record, nalloc_owner_token token,
    nalloc_owner_registry_state desired_state) {
  for (;;) {
    nalloc_owner_registry_result result = NALLOC_OWNER_REGISTRY_INVALID;
    if (desired_state == NALLOC_OWNER_REGISTRY_ACTIVE) {
      result = nalloc_owner_registry_publish_adopted(record, token);
    } else if (desired_state == NALLOC_OWNER_REGISTRY_ABANDONED) {
      result = nalloc_owner_registry_restore_abandoned(record, token);
    } else if (desired_state == NALLOC_OWNER_REGISTRY_QUARANTINED) {
      result = nalloc_owner_registry_quarantine_adopting(record, token);
    } else {
      return false;
    }
    if (result == NALLOC_OWNER_REGISTRY_OK) {
      return true;
    }
    nalloc_owner_registry_snapshot snapshot;
    if (!nalloc_owner_registry_snapshot_read(record, &snapshot) ||
        snapshot.state != NALLOC_OWNER_REGISTRY_ADOPTING ||
        !nalloc_owner_token_equal(snapshot.token, token)) {
      return false;
    }
    /* A retry means a remote publication lease changed the shared count.
     * Continuous interference is system progress; no stopped thread owns the
     * next CAS. */
  }
}

nalloc_owner_recovery_result nalloc_owner_recovery_abandon(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t record_count, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_owner_token token) {
  return nalloc_owner_recovery_abandon_range(set, records, 0U, record_count,
                                             arena, layout, backend, token);
}

nalloc_owner_recovery_result nalloc_owner_recovery_abandon_range(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t first_slot, uint16_t record_count, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_owner_token token) {
  uint16_t slot = 0U;
  uint16_t local_slot = 0U;
  if (set == NULL || records == NULL || arena == NULL || layout == NULL ||
      backend == NULL ||
      !nalloc_owner_recovery_token_slot(token, first_slot, record_count, &slot,
                                        &local_slot) ||
      !nalloc_owner_token_equal(arena->owner, token) ||
      !nalloc_page_arena_is_canonical(arena, layout)) {
    return NALLOC_OWNER_RECOVERY_INVALID;
  }
  nalloc_owned_chunk_manifest *manifest = NULL;
  const nalloc_metadata_transaction_result prepared =
      nalloc_manifest_plane_prepare(layout, slot, token, backend, &manifest);
  if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return prepared.outcome == NALLOC_METADATA_TRANSACTION_INVALID
               ? NALLOC_OWNER_RECOVERY_INVALID
               : NALLOC_OWNER_RECOVERY_METADATA_UNAVAILABLE;
  }
  if (!nalloc_owned_chunk_manifest_publish(manifest, arena, layout)) {
    return NALLOC_OWNER_RECOVERY_INVALID;
  }
  const nalloc_owner_registry_result abandoned =
      nalloc_owner_registry_abandon(&records[local_slot], token);
  if (abandoned != NALLOC_OWNER_REGISTRY_OK) {
    return nalloc_owner_recovery_registry_result(abandoned);
  }
  return nalloc_abandoned_set_publish_range(set, records, first_slot,
                                            record_count,
                                            token) == NALLOC_ABANDONED_SET_OK
             ? NALLOC_OWNER_RECOVERY_OK
             : NALLOC_OWNER_RECOVERY_UNSIGNALED;
}

static nalloc_owner_recovery_result nalloc_owner_recovery_reject(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t first_slot, uint16_t record_count,
    nalloc_owner_registry_record *record, nalloc_owner_token token) {
  if (!nalloc_owner_recovery_transition_until_stable(
          record, token, NALLOC_OWNER_REGISTRY_ABANDONED)) {
    return NALLOC_OWNER_RECOVERY_STRANDED;
  }
  return nalloc_abandoned_set_publish_range(set, records, first_slot,
                                            record_count,
                                            token) == NALLOC_ABANDONED_SET_OK
             ? NALLOC_OWNER_RECOVERY_REJECTED
             : NALLOC_OWNER_RECOVERY_UNSIGNALED;
}

static nalloc_owner_recovery_result
nalloc_owner_recovery_quarantine(nalloc_owner_registry_record *record,
                                 nalloc_owner_token token) {
  return nalloc_owner_recovery_transition_until_stable(
             record, token, NALLOC_OWNER_REGISTRY_QUARANTINED)
             ? NALLOC_OWNER_RECOVERY_QUARANTINED
             : NALLOC_OWNER_RECOVERY_STRANDED;
}

nalloc_owner_recovery_result nalloc_owner_recovery_try_adopt(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t record_count, const nalloc_geometry_layout *layout,
    uint8_t start_group, uint8_t group_budget, nalloc_page_arena *arena,
    nalloc_owner_token *adopted_token) {
  return nalloc_owner_recovery_try_adopt_range(
      set, records, 0U, record_count, layout, start_group, group_budget, arena,
      adopted_token);
}

nalloc_owner_recovery_result nalloc_owner_recovery_try_adopt_range(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t first_slot, uint16_t record_count,
    const nalloc_geometry_layout *layout, uint8_t start_group,
    uint8_t group_budget, nalloc_page_arena *arena,
    nalloc_owner_token *adopted_token) {
  if (set == NULL || records == NULL || layout == NULL || arena == NULL ||
      adopted_token == NULL || record_count == 0U ||
      first_slot >= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      record_count > NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - first_slot) {
    return NALLOC_OWNER_RECOVERY_INVALID;
  }
  nalloc_owner_token token = nalloc_owner_token_invalid();
  const nalloc_abandoned_set_result selected =
      nalloc_abandoned_set_try_adopt_range(set, records, first_slot,
                                           record_count, start_group,
                                           group_budget, &token);
  if (selected == NALLOC_ABANDONED_SET_NONE) {
    return NALLOC_OWNER_RECOVERY_NONE;
  }
  if (selected != NALLOC_ABANDONED_SET_OK) {
    return NALLOC_OWNER_RECOVERY_INVALID;
  }
  uint16_t slot = 0U;
  uint16_t local_slot = 0U;
  if (!nalloc_owner_recovery_token_slot(token, first_slot, record_count, &slot,
                                        &local_slot)) {
    return NALLOC_OWNER_RECOVERY_STRANDED;
  }
  nalloc_page_arena candidate;
  nalloc_owned_chunk_manifest *manifest = NULL;
  if (!nalloc_manifest_plane_resolve(layout, slot, &manifest) ||
      !nalloc_owned_chunk_manifest_restore(manifest, token, layout,
                                           &candidate) ||
      !nalloc_owner_recovery_metadata_is_ready(&candidate, layout) ||
      !nalloc_page_arena_is_canonical(&candidate, layout)) {
    return nalloc_owner_recovery_reject(set, records, first_slot, record_count,
                                        &records[local_slot], token);
  }
  nalloc_page_id first_run = nalloc_page_id_invalid();
  if (nalloc_owner_registry_take_returned_runs(&records[local_slot], token,
                                               &first_run) !=
      NALLOC_OWNER_REGISTRY_OK) {
    return nalloc_owner_recovery_quarantine(&records[local_slot], token);
  }
  const nalloc_returned_run_result reclaimed =
      nalloc_returned_run_reclaim_chain(
          &candidate, layout,
          (nalloc_returned_run_source){nalloc_run_plane_resolve,
                                       (void *)layout},
          first_run);
  if (reclaimed.outcome != NALLOC_RETURNED_RUN_OK) {
    return nalloc_owner_recovery_quarantine(&records[local_slot], token);
  }
  if (!nalloc_owner_recovery_transition_until_stable(
          &records[local_slot], token, NALLOC_OWNER_REGISTRY_ACTIVE)) {
    return NALLOC_OWNER_RECOVERY_STRANDED;
  }
  *arena = candidate;
  *adopted_token = token;
  return NALLOC_OWNER_RECOVERY_OK;
}
