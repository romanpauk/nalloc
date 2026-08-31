#include "nalloc/internal/node_pool.h"

#include <string.h>

#include "nalloc/internal/registry_plane.h"

bool nalloc_node_pool_has_reservation(const nalloc_node_pool *pool) {
  return pool != NULL && pool->reservation.base != 0U &&
         pool->reservation.bytes != 0U;
}

bool nalloc_node_pool_try_sizes(size_t page_size, size_t leading_guard_bytes,
                                uint32_t group_count, size_t *usable_bytes,
                                size_t *reservation_bytes) {
  if (!nalloc_size_is_power_of_two(page_size) ||
      !nalloc_size_is_power_of_two(leading_guard_bytes) ||
      leading_guard_bytes < page_size ||
      leading_guard_bytes % page_size != 0U || group_count == 0U ||
      group_count > NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY ||
      usable_bytes == NULL || reservation_bytes == NULL) {
    return false;
  }
  size_t group_bytes = 0U;
  size_t unaligned_usable = 0U;
  size_t aligned_usable = 0U;
  size_t with_leading_guard = 0U;
  size_t complete = 0U;
  if (!nalloc_size_try_multiply((size_t)group_count,
                                NALLOC_CHUNK_CLAIM_GROUP_BYTES, &group_bytes) ||
      !nalloc_size_try_add(NALLOC_NODE_POOL_GROUPS_OFFSET, group_bytes,
                           &unaligned_usable) ||
      !nalloc_size_try_align_up(unaligned_usable, page_size, &aligned_usable) ||
      !nalloc_size_try_add(aligned_usable, leading_guard_bytes,
                           &with_leading_guard) ||
      !nalloc_size_try_add(with_leading_guard, page_size, &complete)) {
    return false;
  }
  *usable_bytes = aligned_usable;
  *reservation_bytes = complete;
  return true;
}

static bool
nalloc_node_pool_config_is_valid(const nalloc_geometry_layout *layout,
                                 nalloc_node_pool_config config) {
  if (layout == NULL || !nalloc_size_is_power_of_two(layout->page_size) ||
      layout->page_size < NALLOC_OWNER_REGISTRY_RECORD_BYTES ||
      layout->page_size % NALLOC_OWNER_REGISTRY_RECORD_BYTES != 0U ||
      layout->page_size / NALLOC_OWNER_REGISTRY_RECORD_BYTES > UINT16_MAX ||
      layout->ordinary_chunk_count == 0U ||
      layout->ordinary_chunk_count > layout->geometry.chunk_count ||
      config.group_count == 0U ||
      config.group_count > NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY ||
      config.slot_count == 0U ||
      config.first_slot >= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      config.slot_count >
          NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - config.first_slot) {
    return false;
  }
  const uint64_t end_group =
      (uint64_t)config.first_group + (uint64_t)config.group_count;
  const uint64_t end_chunk = end_group * (uint64_t)NALLOC_CHUNK_CLAIM_CAPACITY;
  if (end_group > NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY ||
      end_chunk > layout->ordinary_chunk_count) {
    return false;
  }
  uintptr_t first_record = 0U;
  uintptr_t last_record = 0U;
  return nalloc_geometry_layout_try_registry_record(layout, config.first_slot,
                                                    &first_record) &&
         nalloc_geometry_layout_try_registry_record(
             layout,
             (uint16_t)(config.first_slot + config.slot_count - UINT16_C(1)),
             &last_record);
}

static bool
nalloc_node_pool_metadata_addresses(uintptr_t usable_base, uintptr_t *directory,
                                    uintptr_t *abandoned, uintptr_t *slot_pool,
                                    uintptr_t *maintenance, uintptr_t *groups) {
  return nalloc_uintptr_try_add(usable_base,
                                (uintptr_t)NALLOC_NODE_POOL_DIRECTORY_OFFSET,
                                directory) &&
         nalloc_uintptr_try_add(usable_base,
                                (uintptr_t)NALLOC_NODE_POOL_ABANDONED_OFFSET,
                                abandoned) &&
         nalloc_uintptr_try_add(usable_base,
                                (uintptr_t)NALLOC_NODE_POOL_SLOT_POOL_OFFSET,
                                slot_pool) &&
         nalloc_uintptr_try_add(usable_base,
                                (uintptr_t)NALLOC_NODE_POOL_MAINTENANCE_OFFSET,
                                maintenance) &&
         nalloc_uintptr_try_add(
             usable_base, (uintptr_t)NALLOC_NODE_POOL_GROUPS_OFFSET, groups);
}

static bool
nalloc_node_pool_initialize_metadata(uintptr_t usable_base,
                                     nalloc_node_pool_config config) {
  uintptr_t directory_address = 0U;
  uintptr_t abandoned_address = 0U;
  uintptr_t slot_pool_address = 0U;
  uintptr_t maintenance_address = 0U;
  uintptr_t groups_address = 0U;
  if (!nalloc_node_pool_metadata_addresses(
          usable_base, &directory_address, &abandoned_address,
          &slot_pool_address, &maintenance_address, &groups_address)) {
    return false;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_chunk_claim_directory *const directory =
      (nalloc_chunk_claim_directory *)directory_address;
  nalloc_abandoned_set *const abandoned =
      (nalloc_abandoned_set *)abandoned_address;
  nalloc_registry_slot_pool *const slot_pool =
      (nalloc_registry_slot_pool *)slot_pool_address;
  nalloc_node_maintenance *const maintenance =
      (nalloc_node_maintenance *)maintenance_address;
  nalloc_chunk_claim_group *const groups =
      (nalloc_chunk_claim_group *)groups_address;
  // NOLINTEND(performance-no-int-to-ptr)
  if (!nalloc_chunk_claim_directory_initialize(directory, config.first_group,
                                               config.group_count) ||
      !nalloc_abandoned_set_initialize(abandoned) ||
      !nalloc_registry_slot_pool_initialize(slot_pool, config.first_slot,
                                            config.slot_count) ||
      !nalloc_node_maintenance_initialize(maintenance)) {
    return false;
  }
  for (uint32_t local = 0U; local < config.group_count; ++local) {
    const uint32_t absolute_group = config.first_group + local;
    const nalloc_chunk_id first_chunk = nalloc_chunk_id_make(
        absolute_group * (uint32_t)NALLOC_CHUNK_CLAIM_CAPACITY);
    if (!nalloc_chunk_claim_group_initialize(&groups[local], first_chunk,
                                             NALLOC_CHUNK_CLAIM_CAPACITY)) {
      return false;
    }
  }
  return true;
}

static nalloc_node_pool_result
nalloc_node_pool_prepare_registry(const nalloc_vm_backend *backend,
                                  const nalloc_geometry_layout *layout,
                                  nalloc_node_pool_config config) {
  nalloc_owner_token bootstrap_owner = nalloc_owner_token_invalid();
  if (!nalloc_owner_registry_token_make(config.first_slot, 1U,
                                        &bootstrap_owner)) {
    return (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  const uint16_t records_per_page =
      (uint16_t)(layout->page_size / NALLOC_OWNER_REGISTRY_RECORD_BYTES);
  const uint16_t end_slot = (uint16_t)(config.first_slot + config.slot_count);
  uint16_t slot = config.first_slot;
  while (slot < end_slot) {
    nalloc_owner_registry_record *record = NULL;
    const nalloc_metadata_transaction_result transaction =
        nalloc_registry_plane_prepare(layout, slot, bootstrap_owner, backend,
                                      &record);
    (void)record;
    if (transaction.outcome != NALLOC_METADATA_TRANSACTION_READY) {
      nalloc_node_pool_outcome outcome = NALLOC_NODE_POOL_BOOTSTRAP_INVALID;
      if (transaction.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
          transaction.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE) {
        outcome = NALLOC_NODE_POOL_BOOTSTRAP_RETRYABLE;
      } else if (transaction.outcome ==
                 NALLOC_METADATA_TRANSACTION_QUARANTINED) {
        outcome = NALLOC_NODE_POOL_BOOTSTRAP_QUARANTINED;
      }
      return (nalloc_node_pool_result){outcome, transaction.operation_status};
    }
    const uint16_t page = (uint16_t)(slot / records_per_page);
    const uint32_t next =
        ((uint32_t)page + UINT32_C(1)) * (uint32_t)records_per_page;
    slot = next < end_slot ? (uint16_t)next : end_slot;
  }
  return (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_READY,
                                   NALLOC_VM_OK};
}

static nalloc_node_pool_result nalloc_node_pool_cleanup_failed_bootstrap(
    const nalloc_vm_backend *backend, nalloc_node_pool *candidate,
    nalloc_node_pool_result primary, nalloc_node_pool *output) {
  const nalloc_vm_status cleanup =
      nalloc_vm_release(backend, &candidate->reservation);
  if (cleanup == NALLOC_VM_OK) {
    return primary;
  }
  candidate->state = NALLOC_NODE_POOL_CLEANUP;
  *output = *candidate;
  return (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_CLEANUP_REQUIRED,
                                   cleanup};
}

nalloc_node_pool_result nalloc_node_pool_bootstrap(
    const nalloc_vm_backend *backend, const nalloc_geometry_layout *layout,
    nalloc_node_pool_config config, nalloc_node_pool *pool) {
  if (pool == NULL || nalloc_node_pool_has_reservation(pool) ||
      !nalloc_vm_backend_is_complete(backend) ||
      !nalloc_node_pool_config_is_valid(layout, config)) {
    return (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  nalloc_vm_info info = {0};
  nalloc_vm_status status = nalloc_vm_query(backend, &info);
  if (status != NALLOC_VM_OK) {
    return (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_FAILED, status};
  }
  if (info.page_size != layout->page_size) {
    return (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }

  nalloc_node_pool candidate = {0};
  if (!nalloc_node_pool_try_sizes(info.page_size, info.allocation_granularity,
                                  config.group_count, &candidate.usable_bytes,
                                  &candidate.reservation.bytes)) {
    return (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT};
  }
  const size_t reservation_bytes = candidate.reservation.bytes;
  candidate.reservation = (nalloc_vm_region){0};
  status =
      nalloc_vm_reserve(backend, reservation_bytes, info.allocation_granularity,
                        &candidate.reservation);
  if (status != NALLOC_VM_OK) {
    return (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_FAILED, status};
  }
  candidate.page_size = info.page_size;
  candidate.leading_guard_bytes = info.allocation_granularity;
  candidate.first_group = config.first_group;
  candidate.group_count = config.group_count;
  candidate.first_slot = config.first_slot;
  candidate.slot_count = config.slot_count;
  candidate.state = NALLOC_NODE_POOL_CLEANUP;
  (void)memset(candidate.padding, 0, sizeof(candidate.padding));

  uintptr_t usable_base = 0U;
  size_t expected_usable = 0U;
  size_t expected_reservation = 0U;
  if (candidate.reservation.bytes != reservation_bytes ||
      candidate.reservation.base % info.allocation_granularity != 0U ||
      !nalloc_uintptr_try_add(candidate.reservation.base,
                              (uintptr_t)info.allocation_granularity,
                              &usable_base) ||
      !nalloc_node_pool_try_sizes(
          candidate.page_size, candidate.leading_guard_bytes,
          candidate.group_count, &expected_usable, &expected_reservation) ||
      candidate.usable_bytes != expected_usable ||
      candidate.reservation.bytes != expected_reservation) {
    return nalloc_node_pool_cleanup_failed_bootstrap(
        backend, &candidate,
        (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_FAILED,
                                  NALLOC_VM_SYSTEM_ERROR},
        pool);
  }

  status = nalloc_vm_commit(backend, usable_base, candidate.usable_bytes);
  if (status != NALLOC_VM_OK) {
    return nalloc_node_pool_cleanup_failed_bootstrap(
        backend, &candidate,
        (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_FAILED, status},
        pool);
  }
  if (!nalloc_node_pool_initialize_metadata(usable_base, config)) {
    return nalloc_node_pool_cleanup_failed_bootstrap(
        backend, &candidate,
        (nalloc_node_pool_result){NALLOC_NODE_POOL_BOOTSTRAP_FAILED,
                                  NALLOC_VM_UNSUPPORTED},
        pool);
  }

  const nalloc_node_pool_result bootstrapped =
      nalloc_node_pool_prepare_registry(backend, layout, config);
  if (bootstrapped.outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY) {
    return nalloc_node_pool_cleanup_failed_bootstrap(backend, &candidate,
                                                     bootstrapped, pool);
  }
  candidate.state = NALLOC_NODE_POOL_READY;
  *pool = candidate;
  return bootstrapped;
}

static bool nalloc_node_pool_context_is_valid(const nalloc_node_pool *pool) {
  if (pool == NULL || pool->state != NALLOC_NODE_POOL_READY ||
      !nalloc_node_pool_has_reservation(pool)) {
    return false;
  }
  size_t expected_usable = 0U;
  size_t expected_reservation = 0U;
  return nalloc_node_pool_try_sizes(pool->page_size, pool->leading_guard_bytes,
                                    pool->group_count, &expected_usable,
                                    &expected_reservation) &&
         pool->usable_bytes == expected_usable &&
         pool->reservation.bytes == expected_reservation &&
         pool->reservation.base % pool->leading_guard_bytes == 0U &&
         pool->slot_count != 0U &&
         pool->first_slot < NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX &&
         pool->slot_count <=
             NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - pool->first_slot;
}

bool nalloc_node_pool_is_ready(const nalloc_node_pool *pool) {
  return nalloc_node_pool_context_is_valid(pool);
}

bool nalloc_node_pool_resolve(const nalloc_node_pool *pool,
                              const nalloc_geometry_layout *layout,
                              nalloc_node_pool_components *components) {
  if (!nalloc_node_pool_context_is_valid(pool) || layout == NULL ||
      layout->page_size != pool->page_size || components == NULL ||
      !nalloc_node_pool_config_is_valid(layout,
                                        (nalloc_node_pool_config){
                                            .first_group = pool->first_group,
                                            .group_count = pool->group_count,
                                            .first_slot = pool->first_slot,
                                            .slot_count = pool->slot_count,
                                        })) {
    return false;
  }
  uintptr_t usable_base = 0U;
  uintptr_t directory_address = 0U;
  uintptr_t abandoned_address = 0U;
  uintptr_t slot_pool_address = 0U;
  uintptr_t maintenance_address = 0U;
  uintptr_t groups_address = 0U;
  uintptr_t registry_address = 0U;
  if (!nalloc_uintptr_try_add(pool->reservation.base,
                              (uintptr_t)pool->leading_guard_bytes,
                              &usable_base) ||
      !nalloc_node_pool_metadata_addresses(
          usable_base, &directory_address, &abandoned_address,
          &slot_pool_address, &maintenance_address, &groups_address) ||
      !nalloc_geometry_layout_try_registry_record(layout, pool->first_slot,
                                                  &registry_address)) {
    return false;
  }
  const nalloc_node_pool_components candidate = {
      // NOLINTBEGIN(performance-no-int-to-ptr)
      .claim_directory = (nalloc_chunk_claim_directory *)directory_address,
      .abandoned = (nalloc_abandoned_set *)abandoned_address,
      .slot_pool = (nalloc_registry_slot_pool *)slot_pool_address,
      .maintenance = (nalloc_node_maintenance *)maintenance_address,
      .claim_groups = (nalloc_chunk_claim_group *)groups_address,
      .registry_records = (nalloc_owner_registry_record *)registry_address,
      // NOLINTEND(performance-no-int-to-ptr)
      .group_count = pool->group_count,
      .first_slot = pool->first_slot,
      .slot_count = pool->slot_count,
  };
  *components = candidate;
  return true;
}

bool nalloc_node_pool_is_canonical(const nalloc_node_pool *pool,
                                   const nalloc_geometry_layout *layout) {
  nalloc_node_pool_components components;
  if (!nalloc_node_pool_resolve(pool, layout, &components) ||
      !nalloc_chunk_claim_directory_is_canonical(components.claim_directory) ||
      !nalloc_abandoned_set_is_canonical(components.abandoned,
                                         components.slot_count) ||
      !nalloc_registry_slot_pool_is_canonical(components.slot_pool) ||
      !nalloc_node_maintenance_is_canonical(components.maintenance,
                                            components.registry_records,
                                            components.slot_count)) {
    return false;
  }
  for (uint32_t group = 0U; group < components.group_count; ++group) {
    if (!nalloc_chunk_claim_group_is_canonical(
            &components.claim_groups[group])) {
      return false;
    }
  }
  for (uint16_t local = 0U; local < components.slot_count; ++local) {
    nalloc_owner_registry_record *resolved = NULL;
    const uint16_t slot = (uint16_t)(components.first_slot + local);
    if (!nalloc_registry_plane_resolve(layout, slot, &resolved) ||
        resolved != &components.registry_records[local] ||
        !nalloc_owner_registry_is_canonical(resolved)) {
      return false;
    }
  }
  for (size_t index = 0U; index < sizeof(pool->padding); ++index) {
    if (pool->padding[index] != 0U) {
      return false;
    }
  }
  return true;
}

nalloc_vm_status nalloc_node_pool_release(const nalloc_vm_backend *backend,
                                          nalloc_node_pool *pool) {
  if (!nalloc_vm_backend_is_complete(backend) || pool == NULL ||
      !nalloc_node_pool_has_reservation(pool) ||
      (pool->state != NALLOC_NODE_POOL_READY &&
       pool->state != NALLOC_NODE_POOL_CLEANUP)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const nalloc_vm_region reservation = pool->reservation;
  *pool = (nalloc_node_pool){0};
  pool->reservation = reservation;
  pool->state = NALLOC_NODE_POOL_CLEANUP;
  const nalloc_vm_status status =
      nalloc_vm_release(backend, &pool->reservation);
  if (status == NALLOC_VM_OK) {
    *pool = (nalloc_node_pool){0};
  }
  return status;
}
