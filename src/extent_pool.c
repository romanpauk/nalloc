#include "nalloc/internal/extent_pool.h"

#include <string.h>

/* A named packing point lets Clang fold repeated two-byte return sequences. */
static nalloc_extent_pool_status
nalloc_extent_pool_pack(nalloc_extent_pool_outcome outcome,
                        nalloc_vm_status operation_status) {
  return (nalloc_extent_pool_status){outcome, operation_status};
}

bool nalloc_extent_pool_has_reservation(const nalloc_extent_pool *pool) {
  return pool != NULL && pool->reservation.base != 0U &&
         pool->reservation.bytes != 0U;
}

static bool
nalloc_extent_pool_profile_group_count(nalloc_geometry_profile profile,
                                       uint16_t *group_count) {
  const nalloc_extent_partition_record *const partition =
      nalloc_extent_partition_try_record(profile);
  if (partition == NULL || group_count == NULL ||
      !nalloc_extent_partition_is_canonical(
          profile, partition, nalloc_extent_partition_class_spans[profile])) {
    return false;
  }
  uint32_t total = 0U;
  for (uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
    uint16_t count = 0U;
    if (!nalloc_extent_partition_try_group_count(
            profile, nalloc_extent_class_id_make(index), &count) ||
        count == 0U || count > NALLOC_EXTENT_POOL_CLASS_GROUP_COUNT_MAX ||
        total >
            (uint32_t)NALLOC_EXTENT_POOL_GROUP_COUNT_MAX - (uint32_t)count) {
      return false;
    }
    total += count;
  }
  if (total == 0U || total > (uint32_t)NALLOC_EXTENT_POOL_GROUP_COUNT_MAX) {
    return false;
  }
  *group_count = (uint16_t)total;
  return true;
}

static bool
nalloc_extent_pool_expected_group_count(nalloc_geometry_profile profile,
                                        uint16_t *group_count) {
  if (group_count == NULL) {
    return false;
  }
  switch (profile) {
  case NALLOC_GEOMETRY_G16:
    *group_count = UINT16_C(1510);
    return true;
  case NALLOC_GEOMETRY_G4:
    *group_count = UINT16_C(386);
    return true;
  case NALLOC_GEOMETRY_G1:
    *group_count = UINT16_C(112);
    return true;
  default:
    return false;
  }
}

static bool nalloc_extent_pool_try_sizes_for_count(size_t page_size,
                                                   size_t leading_guard_bytes,
                                                   uint16_t count,
                                                   size_t *usable_bytes,
                                                   size_t *reservation_bytes) {
  if (!nalloc_size_is_power_of_two(page_size) ||
      page_size != NALLOC_EXTENT_POOL_DIRECTORY_PAGE_BYTES ||
      !nalloc_size_is_power_of_two(leading_guard_bytes) ||
      leading_guard_bytes < page_size ||
      leading_guard_bytes % page_size != 0U || count == 0U ||
      count > NALLOC_EXTENT_POOL_GROUP_COUNT_MAX || usable_bytes == NULL ||
      reservation_bytes == NULL) {
    return false;
  }
  size_t group_bytes = 0U;
  size_t raw_usable = 0U;
  size_t aligned_usable = 0U;
  size_t guarded = 0U;
  size_t complete = 0U;
  if (!nalloc_size_try_multiply((size_t)count, NALLOC_EXTENT_CLASS_GROUP_BYTES,
                                &group_bytes) ||
      !nalloc_size_try_add(NALLOC_EXTENT_POOL_GROUPS_OFFSET, group_bytes,
                           &raw_usable) ||
      !nalloc_size_try_align_up(raw_usable, page_size, &aligned_usable) ||
      !nalloc_size_try_add(aligned_usable, leading_guard_bytes, &guarded) ||
      !nalloc_size_try_add(guarded, page_size, &complete)) {
    return false;
  }
  *usable_bytes = aligned_usable;
  *reservation_bytes = complete;
  return true;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool nalloc_extent_pool_try_sizes(size_t page_size, size_t leading_guard_bytes,
                                  nalloc_geometry_profile profile,
                                  uint16_t *group_count, size_t *usable_bytes,
                                  size_t *reservation_bytes) {
  uint16_t count = 0U;
  if (group_count == NULL ||
      !nalloc_extent_pool_profile_group_count(profile, &count)) {
    return false;
  }
  if (!nalloc_extent_pool_try_sizes_for_count(page_size, leading_guard_bytes,
                                              count, usable_bytes,
                                              reservation_bytes)) {
    return false;
  }
  *group_count = count;
  return true;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static bool
nalloc_extent_pool_layout_is_supported(const nalloc_geometry_layout *layout) {
  if (layout == NULL || layout->page_size != NALLOC_EXTENT_PAGE_BYTES ||
      layout->geometry.profile >= NALLOC_EXTENT_PARTITION_PROFILE_COUNT) {
    return false;
  }
  const nalloc_extent_partition_record *const partition =
      nalloc_extent_partition_try_record(layout->geometry.profile);
  return partition != NULL &&
         partition->chunk_count == layout->geometry.chunk_count &&
         partition->ordinary_chunk_count == layout->ordinary_chunk_count;
}

static bool nalloc_extent_pool_addresses(uintptr_t usable_base,
                                         uintptr_t *directory,
                                         uintptr_t *groups) {
  return nalloc_uintptr_try_add(usable_base,
                                (uintptr_t)NALLOC_EXTENT_POOL_DIRECTORY_OFFSET,
                                directory) &&
         nalloc_uintptr_try_add(
             usable_base, (uintptr_t)NALLOC_EXTENT_POOL_GROUPS_OFFSET, groups);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static bool
nalloc_extent_pool_initialize_metadata(uintptr_t usable_base,
                                       nalloc_geometry_profile profile,
                                       uint16_t expected_group_count) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  uintptr_t directory_address = 0U;
  uintptr_t groups_address = 0U;
  if (!nalloc_extent_pool_addresses(usable_base, &directory_address,
                                    &groups_address)) {
    return false;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_extent_pool_directory *const directory =
      (nalloc_extent_pool_directory *)directory_address;
  nalloc_extent_class_group *const groups =
      (nalloc_extent_class_group *)groups_address;
  // NOLINTEND(performance-no-int-to-ptr)
  (void)memset(directory, 0, sizeof(*directory));
  uint16_t flattened = 0U;
  for (uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
    const nalloc_extent_class_id extent_class =
        nalloc_extent_class_id_make(index);
    uint16_t count = 0U;
    if (!nalloc_extent_partition_try_group_count(profile, extent_class,
                                                 &count) ||
        count == 0U || flattened > expected_group_count ||
        count > (uint16_t)(expected_group_count - flattened)) {
      return false;
    }
    directory->extent_classes[index] =
        (nalloc_extent_pool_class_record){flattened, count};
    for (uint16_t local = 0U; local < count; ++local) {
      nalloc_extent_partition_group_config config;
      if (!nalloc_extent_partition_try_group_config(
              profile, extent_class, nalloc_extent_group_id_make(local),
              &config) ||
          !nalloc_extent_class_group_initialize(
              &groups[flattened + local], config.extent_class,
              config.first_chunk, config.extent_count)) {
        return false;
      }
    }
    flattened = (uint16_t)(flattened + count);
  }
  if (flattened != expected_group_count) {
    return false;
  }
  directory->group_count = flattened;
  directory->profile = profile;
  directory->reserved = 0U;
  (void)memset(directory->padding, 0, sizeof(directory->padding));
  return true;
}

static nalloc_extent_pool_status nalloc_extent_pool_cleanup_failed_bootstrap(
    const nalloc_vm_backend *backend, nalloc_extent_pool *bootstrap_pool,
    nalloc_extent_pool_status primary_status, nalloc_extent_pool *pool) {
  const nalloc_vm_status cleanup =
      nalloc_vm_release(backend, &bootstrap_pool->reservation);
  if (cleanup == NALLOC_VM_OK) {
    return primary_status;
  }
  bootstrap_pool->state = NALLOC_EXTENT_POOL_CLEANUP;
  *pool = *bootstrap_pool;
  return nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_CLEANUP_REQUIRED,
                                 cleanup);
}

nalloc_extent_pool_status
nalloc_extent_pool_bootstrap(const nalloc_vm_backend *backend,
                             const nalloc_geometry_layout *layout,
                             nalloc_extent_pool *pool) {
  if (pool == NULL || nalloc_extent_pool_has_reservation(pool) ||
      !nalloc_vm_backend_is_complete(backend) ||
      !nalloc_extent_pool_layout_is_supported(layout)) {
    return nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_INVALID,
                                   NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_vm_info info = {0};
  nalloc_vm_status status = nalloc_vm_query(backend, &info);
  if (status != NALLOC_VM_OK) {
    return nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_FAILED, status);
  }
  if (info.page_size != layout->page_size) {
    return nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_INVALID,
                                   NALLOC_VM_INVALID_ARGUMENT);
  }

  nalloc_extent_pool bootstrap_pool = {0};
  if (!nalloc_extent_pool_try_sizes(
          info.page_size, info.allocation_granularity, layout->geometry.profile,
          &bootstrap_pool.group_count, &bootstrap_pool.usable_bytes,
          &bootstrap_pool.reservation.bytes)) {
    return nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_INVALID,
                                   NALLOC_VM_INVALID_ARGUMENT);
  }
  const size_t reservation_bytes = bootstrap_pool.reservation.bytes;
  bootstrap_pool.reservation = (nalloc_vm_region){0};
  status =
      nalloc_vm_reserve(backend, reservation_bytes, info.allocation_granularity,
                        &bootstrap_pool.reservation);
  if (status != NALLOC_VM_OK) {
    return nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_FAILED, status);
  }
  bootstrap_pool.page_size = info.page_size;
  bootstrap_pool.leading_guard_bytes = info.allocation_granularity;
  bootstrap_pool.profile = layout->geometry.profile;
  bootstrap_pool.state = NALLOC_EXTENT_POOL_CLEANUP;
  (void)memset(bootstrap_pool.padding, 0, sizeof(bootstrap_pool.padding));

  uintptr_t usable_base = 0U;
  if (bootstrap_pool.reservation.bytes != reservation_bytes ||
      bootstrap_pool.reservation.base % info.allocation_granularity != 0U ||
      !nalloc_uintptr_try_add(bootstrap_pool.reservation.base,
                              (uintptr_t)info.allocation_granularity,
                              &usable_base)) {
    return nalloc_extent_pool_cleanup_failed_bootstrap(
        backend, &bootstrap_pool,
        nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_FAILED,
                                NALLOC_VM_SYSTEM_ERROR),
        pool);
  }
  status = nalloc_vm_commit(backend, usable_base, bootstrap_pool.usable_bytes);
  if (status != NALLOC_VM_OK) {
    return nalloc_extent_pool_cleanup_failed_bootstrap(
        backend, &bootstrap_pool,
        nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_FAILED, status),
        pool);
  }
  if (!nalloc_extent_pool_initialize_metadata(
          usable_base, bootstrap_pool.profile, bootstrap_pool.group_count)) {
    return nalloc_extent_pool_cleanup_failed_bootstrap(
        backend, &bootstrap_pool,
        nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_FAILED,
                                NALLOC_VM_UNSUPPORTED),
        pool);
  }
  bootstrap_pool.state = NALLOC_EXTENT_POOL_PUBLISHED;
  *pool = bootstrap_pool;
  return nalloc_extent_pool_pack(NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED,
                                 NALLOC_VM_OK);
}

static bool
nalloc_extent_pool_handle_is_canonical(const nalloc_extent_pool *pool) {
  if (pool == NULL || pool->state != NALLOC_EXTENT_POOL_PUBLISHED ||
      !nalloc_extent_pool_has_reservation(pool)) {
    return false;
  }
  uint16_t expected_groups = 0U;
  size_t expected_usable = 0U;
  size_t expected_reservation = 0U;
  return nalloc_extent_pool_expected_group_count(pool->profile,
                                                 &expected_groups) &&
         nalloc_extent_pool_try_sizes_for_count(
             pool->page_size, pool->leading_guard_bytes, expected_groups,
             &expected_usable, &expected_reservation) &&
         pool->group_count == expected_groups &&
         pool->usable_bytes == expected_usable &&
         pool->reservation.bytes == expected_reservation &&
         pool->reservation.base % pool->leading_guard_bytes == 0U;
}

bool nalloc_extent_pool_is_published(const nalloc_extent_pool *pool) {
  return nalloc_extent_pool_handle_is_canonical(pool);
}

bool nalloc_extent_pool_resolve(const nalloc_extent_pool *pool,
                                nalloc_extent_pool_components *components) {
  if (!nalloc_extent_pool_handle_is_canonical(pool) || components == NULL) {
    return false;
  }
  uintptr_t usable_base = 0U;
  uintptr_t directory_address = 0U;
  uintptr_t groups_address = 0U;
  if (!nalloc_uintptr_try_add(pool->reservation.base,
                              (uintptr_t)pool->leading_guard_bytes,
                              &usable_base) ||
      !nalloc_extent_pool_addresses(usable_base, &directory_address,
                                    &groups_address)) {
    return false;
  }
  *components = (nalloc_extent_pool_components){
      // NOLINTBEGIN(performance-no-int-to-ptr)
      .directory = (const nalloc_extent_pool_directory *)directory_address,
      .groups = (nalloc_extent_class_group *)groups_address,
      // NOLINTEND(performance-no-int-to-ptr)
      .group_count = pool->group_count,
      .reserved = 0U,
  };
  return true;
}

static bool nalloc_extent_pool_try_class_record(
    const nalloc_extent_pool_components *components,
    nalloc_extent_class_id extent_class,
    nalloc_extent_pool_class_record *record) {
  if (components == NULL || record == NULL ||
      !nalloc_extent_class_id_is_valid(extent_class) ||
      extent_class.value >= NALLOC_EXTENT_CLASS_COUNT) {
    return false;
  }
  const nalloc_extent_pool_class_record class_record =
      components->directory->extent_classes[extent_class.value];
  if (class_record.group_count == 0U ||
      class_record.first_group >= components->group_count ||
      class_record.group_count >
          components->group_count - class_record.first_group) {
    return false;
  }
  *record = class_record;
  return true;
}

bool nalloc_extent_pool_group_resolve(const nalloc_extent_pool *pool,
                                      nalloc_extent_class_id extent_class,
                                      nalloc_extent_group_id group,
                                      nalloc_extent_class_group **resolved) {
  nalloc_extent_pool_components components;
  nalloc_extent_pool_class_record class_record;
  if (resolved == NULL || !nalloc_extent_group_id_is_valid(group) ||
      !nalloc_extent_pool_resolve(pool, &components) ||
      !nalloc_extent_pool_try_class_record(&components, extent_class,
                                           &class_record) ||
      group.value >= class_record.group_count) {
    return false;
  }
  nalloc_extent_class_group *const class_group =
      &components.groups[class_record.first_group + group.value];
  if (class_group->extent_class.value != extent_class.value) {
    return false;
  }
  *resolved = class_group;
  return true;
}

bool nalloc_extent_pool_try_claim(nalloc_extent_pool *pool,
                                  nalloc_extent_class_id extent_class,
                                  nalloc_extent_group_id start_group,
                                  nalloc_extent_id start_extent,
                                  nalloc_extent_group_id *claimed_group,
                                  nalloc_extent_id *claimed_extent,
                                  nalloc_page_id *anchor_page) {
  nalloc_extent_pool_components components;
  nalloc_extent_pool_class_record class_record;
  if (!nalloc_extent_group_id_is_valid(start_group) ||
      !nalloc_extent_id_is_valid(start_extent) || claimed_group == NULL ||
      claimed_extent == NULL || anchor_page == NULL ||
      !nalloc_extent_pool_resolve(pool, &components) ||
      !nalloc_extent_pool_try_class_record(&components, extent_class,
                                           &class_record) ||
      start_group.value >= class_record.group_count) {
    return false;
  }
  uint16_t local = start_group.value;
  for (uint16_t inspected = 0U; inspected < class_record.group_count;
       ++inspected) {
    nalloc_extent_class_group *const group =
        &components.groups[class_record.first_group + local];
    if (group->extent_class.value != extent_class.value ||
        group->extent_count == 0U ||
        group->extent_count > NALLOC_EXTENT_CLASS_GROUP_CAPACITY) {
      return false;
    }
    const nalloc_extent_id hint = nalloc_extent_id_make(
        (uint16_t)(start_extent.value % group->extent_count));
    nalloc_extent_id extent = nalloc_extent_id_invalid();
    nalloc_page_id page = nalloc_page_id_invalid();
    if (nalloc_extent_class_group_try_claim(group, hint, &extent, &page)) {
      *claimed_group = nalloc_extent_group_id_make(local);
      *claimed_extent = extent;
      *anchor_page = page;
      return true;
    }
    local = (uint16_t)(local + UINT16_C(1));
    if (local == class_record.group_count) {
      local = 0U;
    }
  }
  return false;
}

bool nalloc_extent_pool_try_claim_extent(nalloc_extent_pool *pool,
                                         nalloc_extent_class_id extent_class,
                                         nalloc_extent_group_id group,
                                         nalloc_extent_id extent,
                                         nalloc_page_id *anchor_page) {
  nalloc_extent_class_group *resolved = NULL;
  return nalloc_extent_pool_group_resolve(pool, extent_class, group,
                                          &resolved) &&
         nalloc_extent_class_group_try_claim_extent(resolved, extent,
                                                    anchor_page);
}

bool nalloc_extent_pool_try_release_extent(nalloc_extent_pool *pool,
                                           nalloc_extent_class_id extent_class,
                                           nalloc_extent_group_id group,
                                           nalloc_page_id anchor_page) {
  nalloc_extent_class_group *resolved = NULL;
  return nalloc_extent_pool_group_resolve(pool, extent_class, group,
                                          &resolved) &&
         nalloc_extent_class_try_group_release(resolved, anchor_page);
}

bool nalloc_extent_pool_atomics_are_lock_free(const nalloc_extent_pool *pool) {
  nalloc_extent_pool_components components;
  if (!nalloc_extent_pool_resolve(pool, &components)) {
    return false;
  }
  for (uint16_t group = 0U; group < components.group_count; ++group) {
    if (!nalloc_extent_class_group_atomics_are_lock_free(
            &components.groups[group])) {
      return false;
    }
  }
  return true;
}

bool nalloc_extent_pool_is_canonical(const nalloc_extent_pool *pool) {
  nalloc_extent_pool_components components;
  if (!nalloc_extent_pool_resolve(pool, &components) ||
      components.reserved != 0U ||
      components.directory->group_count != components.group_count ||
      components.directory->profile != pool->profile ||
      components.directory->reserved != 0U) {
    return false;
  }
  for (size_t index = 0U; index < sizeof(components.directory->padding);
       ++index) {
    if (components.directory->padding[index] != 0U) {
      return false;
    }
  }
  uint16_t flattened = 0U;
  for (uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
    const nalloc_extent_class_id extent_class =
        nalloc_extent_class_id_make(index);
    uint16_t expected_count = 0U;
    nalloc_extent_pool_class_record class_record;
    if (!nalloc_extent_partition_try_group_count(pool->profile, extent_class,
                                                 &expected_count) ||
        !nalloc_extent_pool_try_class_record(&components, extent_class,
                                             &class_record) ||
        class_record.first_group != flattened ||
        class_record.group_count != expected_count) {
      return false;
    }
    for (uint16_t local = 0U; local < class_record.group_count; ++local) {
      if (!nalloc_extent_class_group_is_canonical(
              &components.groups[flattened + local])) {
        return false;
      }
    }
    flattened = (uint16_t)(flattened + class_record.group_count);
  }
  if (flattened != components.group_count) {
    return false;
  }
  for (size_t index = 0U; index < sizeof(pool->padding); ++index) {
    if (pool->padding[index] != 0U) {
      return false;
    }
  }
  return true;
}

nalloc_vm_status nalloc_extent_pool_release(const nalloc_vm_backend *backend,
                                            nalloc_extent_pool *pool) {
  if (!nalloc_vm_backend_is_complete(backend) || pool == NULL ||
      !nalloc_extent_pool_has_reservation(pool) ||
      (pool->state != NALLOC_EXTENT_POOL_PUBLISHED &&
       pool->state != NALLOC_EXTENT_POOL_CLEANUP)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const nalloc_vm_region reservation = pool->reservation;
  *pool = (nalloc_extent_pool){0};
  pool->reservation = reservation;
  pool->state = NALLOC_EXTENT_POOL_CLEANUP;
  const nalloc_vm_status status =
      nalloc_vm_release(backend, &pool->reservation);
  if (status == NALLOC_VM_OK) {
    *pool = (nalloc_extent_pool){0};
  }
  return status;
}
