#include "nalloc/internal/owner_domain.h"

#include "nalloc/internal/registry_plane.h"
#include "nalloc/internal/registry_slot_pool.h"

static bool nalloc_owner_domain_is_inactive(const nalloc_owner_domain *domain) {
  if (domain == NULL) {
    return false;
  }
  const unsigned char *const bytes = (const unsigned char *)domain;
  for (size_t index = 0U; index < sizeof(*domain); ++index) {
    if (bytes[index] != 0U) {
      return false;
    }
  }
  return true;
}

bool nalloc_owner_domain_initialize(nalloc_owner_domain *domain) {
  if (domain == NULL) {
    return false;
  }
  *domain = (nalloc_owner_domain){0};
  return true;
}

bool nalloc_owner_domain_is_registered(const nalloc_owner_domain *domain) {
  uint16_t slot = 0U;
  uint32_t generation = 0U;
  return domain != NULL && nalloc_owner_registry_token_decode(
                               domain->arena.owner, &slot, &generation);
}

static bool nalloc_owner_domain_slot_is_in_node(
    const nalloc_node_pool_components *components, uint16_t slot) {
  return components != NULL && slot >= components->first_slot &&
         (uint16_t)(slot - components->first_slot) < components->slot_count;
}

static nalloc_owner_registry_record *nalloc_owner_domain_resolve_record(
    const nalloc_geometry_layout *layout,
    const nalloc_node_pool_components *components, uint16_t slot) {
  nalloc_owner_registry_record *record = NULL;
  if (!nalloc_owner_domain_slot_is_in_node(components, slot) ||
      !nalloc_registry_plane_resolve(layout, slot, &record)) {
    return NULL;
  }
  return record;
}

static nalloc_owner_domain_result nalloc_owner_domain_abort_activation(
    nalloc_registry_slot_pool *slot_pool, nalloc_owner_registry_record *record,
    nalloc_slot_id slot, nalloc_owner_token token) {
  if (nalloc_owner_registry_begin_close(record, token,
                                        NALLOC_OWNER_REGISTRY_ACTIVE) ==
          NALLOC_OWNER_REGISTRY_OK &&
      nalloc_owner_registry_finish_close(record, token) ==
          NALLOC_OWNER_REGISTRY_OK &&
      nalloc_registry_slot_pool_release_checked(slot_pool, slot)) {
    return NALLOC_OWNER_DOMAIN_INVALID;
  }
  return NALLOC_OWNER_DOMAIN_QUARANTINED;
}

nalloc_owner_domain_result nalloc_owner_domain_register(
    const nalloc_node_pool *pool, const nalloc_geometry_layout *layout,
    uint16_t start_local, nalloc_owner_domain *domain) {
  nalloc_node_pool_components components;
  if (!nalloc_owner_domain_is_inactive(domain) ||
      !nalloc_node_pool_resolve(pool, layout, &components) ||
      start_local >= components.slot_count) {
    return NALLOC_OWNER_DOMAIN_INVALID;
  }

  nalloc_slot_id slot = nalloc_slot_id_invalid();
  const nalloc_registry_slot_pool_result acquired =
      nalloc_registry_slot_pool_try_acquire(components.slot_pool, start_local,
                                            &slot);
  if (acquired != NALLOC_REGISTRY_SLOT_POOL_ACQUIRED) {
    return acquired == NALLOC_REGISTRY_SLOT_POOL_UNAVAILABLE
               ? NALLOC_OWNER_DOMAIN_UNAVAILABLE
               : NALLOC_OWNER_DOMAIN_INVALID;
  }

  nalloc_owner_registry_record *const record =
      nalloc_owner_domain_resolve_record(layout, &components, slot.value);
  if (record == NULL) {
    /* READY promised this record was prepared. Do not recycle a slot whose
     * guarded target can no longer be resolved. */
    return NALLOC_OWNER_DOMAIN_QUARANTINED;
  }

  nalloc_owner_token token = nalloc_owner_token_invalid();
  const nalloc_owner_registry_result activated =
      nalloc_owner_registry_activate(record, slot.value, &token);
  if (activated != NALLOC_OWNER_REGISTRY_OK) {
    /* Generation exhaustion terminally quarantines the record. Any other
     * mismatch violates the slot-pool/registry invariant. In either case the
     * acquired bit remains clear. */
    return NALLOC_OWNER_DOMAIN_QUARANTINED;
  }

  if (!nalloc_page_arena_initialize(&domain->arena, token)) {
    return nalloc_owner_domain_abort_activation(components.slot_pool, record,
                                                slot, token);
  }
  return NALLOC_OWNER_DOMAIN_OK;
}

static bool nalloc_owner_domain_snapshot_matches(
    const nalloc_owner_registry_snapshot *snapshot, nalloc_owner_token token) {
  return snapshot != NULL && nalloc_owner_token_equal(snapshot->token, token);
}

static nalloc_owner_domain_result
nalloc_owner_domain_prepare_close(nalloc_owner_registry_record *record,
                                  nalloc_owner_token token) {
  nalloc_owner_registry_snapshot snapshot;
  if (!nalloc_owner_registry_snapshot_read(record, &snapshot) ||
      !nalloc_owner_domain_snapshot_matches(&snapshot, token)) {
    return NALLOC_OWNER_DOMAIN_QUARANTINED;
  }
  if (snapshot.state == NALLOC_OWNER_REGISTRY_CLOSING) {
    return NALLOC_OWNER_DOMAIN_OK;
  }
  if (snapshot.state != NALLOC_OWNER_REGISTRY_ACTIVE) {
    return NALLOC_OWNER_DOMAIN_QUARANTINED;
  }

  const nalloc_owner_registry_result begun = nalloc_owner_registry_begin_close(
      record, token, NALLOC_OWNER_REGISTRY_ACTIVE);
  if (begun == NALLOC_OWNER_REGISTRY_OK) {
    return NALLOC_OWNER_DOMAIN_OK;
  }

  /* A publisher can change only the count between our load and CAS. One
   * acquire recheck classifies the interference; close does not retry here. */
  if (!nalloc_owner_registry_snapshot_read(record, &snapshot) ||
      !nalloc_owner_domain_snapshot_matches(&snapshot, token)) {
    return NALLOC_OWNER_DOMAIN_QUARANTINED;
  }
  if (snapshot.state == NALLOC_OWNER_REGISTRY_CLOSING) {
    return NALLOC_OWNER_DOMAIN_OK;
  }
  return snapshot.state == NALLOC_OWNER_REGISTRY_ACTIVE
             ? NALLOC_OWNER_DOMAIN_RETRYABLE
             : NALLOC_OWNER_DOMAIN_QUARANTINED;
}

nalloc_owner_domain_result
nalloc_owner_domain_close(const nalloc_node_pool *pool,
                          const nalloc_geometry_layout *layout,
                          nalloc_owner_domain *domain) {
  nalloc_node_pool_components components;
  uint16_t slot = 0U;
  uint32_t generation = 0U;
  if (domain == NULL ||
      !nalloc_owner_registry_token_decode(domain->arena.owner, &slot,
                                          &generation) ||
      !nalloc_node_pool_resolve(pool, layout, &components) ||
      !nalloc_owner_domain_slot_is_in_node(&components, slot) ||
      !nalloc_page_arena_structure_is_canonical(&domain->arena, layout)) {
    return NALLOC_OWNER_DOMAIN_INVALID;
  }
  (void)generation;
  if (domain->arena.chunk_count != 0U ||
      domain->arena.described_chunk_mask != 0U) {
    return NALLOC_OWNER_DOMAIN_NOT_EMPTY;
  }

  nalloc_owner_registry_record *const record =
      nalloc_owner_domain_resolve_record(layout, &components, slot);
  if (record == NULL) {
    return NALLOC_OWNER_DOMAIN_QUARANTINED;
  }
  const nalloc_owner_domain_result prepared =
      nalloc_owner_domain_prepare_close(record, domain->arena.owner);
  if (prepared != NALLOC_OWNER_DOMAIN_OK) {
    return prepared;
  }

  const nalloc_owner_registry_result finished =
      nalloc_owner_registry_finish_close(record, domain->arena.owner);
  if (finished != NALLOC_OWNER_REGISTRY_OK) {
    nalloc_owner_registry_snapshot snapshot;
    return nalloc_owner_registry_snapshot_read(record, &snapshot) &&
                   nalloc_owner_domain_snapshot_matches(&snapshot,
                                                        domain->arena.owner) &&
                   snapshot.state == NALLOC_OWNER_REGISTRY_CLOSING
               ? NALLOC_OWNER_DOMAIN_PENDING
               : NALLOC_OWNER_DOMAIN_QUARANTINED;
  }

  const bool released = nalloc_registry_slot_pool_release_checked(
      components.slot_pool, nalloc_slot_id_make(slot));
  /* Once AVAILABLE is published, this token can no longer be used even if a
   * corrupted slot pool reports a duplicate release. */
  (void)nalloc_owner_domain_initialize(domain);
  return released ? NALLOC_OWNER_DOMAIN_OK : NALLOC_OWNER_DOMAIN_QUARANTINED;
}

bool nalloc_owner_domain_is_canonical(const nalloc_owner_domain *domain,
                                      const nalloc_node_pool *pool,
                                      const nalloc_geometry_layout *layout) {
  if (nalloc_owner_domain_is_inactive(domain)) {
    return true;
  }
  nalloc_node_pool_components components;
  uint16_t slot = 0U;
  uint32_t generation = 0U;
  if (domain == NULL ||
      !nalloc_owner_registry_token_decode(domain->arena.owner, &slot,
                                          &generation) ||
      !nalloc_node_pool_resolve(pool, layout, &components) ||
      !nalloc_page_arena_is_canonical(&domain->arena, layout)) {
    return false;
  }
  (void)generation;
  nalloc_owner_registry_record *const record =
      nalloc_owner_domain_resolve_record(layout, &components, slot);
  nalloc_owner_registry_snapshot snapshot;
  return record != NULL &&
         nalloc_owner_registry_snapshot_read(record, &snapshot) &&
         nalloc_owner_domain_snapshot_matches(&snapshot, domain->arena.owner) &&
         (snapshot.state == NALLOC_OWNER_REGISTRY_ACTIVE ||
          (snapshot.state == NALLOC_OWNER_REGISTRY_CLOSING &&
           domain->arena.chunk_count == 0U));
}
