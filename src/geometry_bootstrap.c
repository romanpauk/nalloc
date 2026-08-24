#include "nalloc/internal/geometry_bootstrap.h"

static bool
nalloc_geometry_region_kind_is_valid(nalloc_geometry_region_kind region_kind) {
  return region_kind < NALLOC_GEOMETRY_REGION_COUNT;
}

const char *
nalloc_geometry_region_name(nalloc_geometry_region_kind region_kind) {
  switch (region_kind) {
  case NALLOC_GEOMETRY_REGION_PAYLOAD:
    return "payload";
  case NALLOC_GEOMETRY_REGION_DESCRIPTOR:
    return "descriptor";
  case NALLOC_GEOMETRY_REGION_LOCAL:
    return "local";
  case NALLOC_GEOMETRY_REGION_REMOTE:
    return "remote";
  case NALLOC_GEOMETRY_REGION_RUN:
    return "run";
  case NALLOC_GEOMETRY_REGION_CHUNK:
    return "chunk";
  default:
    return "invalid";
  }
}

bool nalloc_geometry_layout_has_reservations(
    const nalloc_geometry_layout *layout) {
  if (layout == NULL) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_GEOMETRY_REGION_COUNT; ++index) {
    if (layout->reservations[index].base != 0U) {
      return true;
    }
  }
  return false;
}

bool nalloc_geometry_chunk_shard_stride(size_t page_size, size_t *stride) {
  size_t record_bytes = 0U;
  return nalloc_size_multiply_checked(NALLOC_GEOMETRY_CHUNK_RECORD_GROUP,
                                      NALLOC_GEOMETRY_CHUNK_RECORD_BYTES,
                                      &record_bytes) &&
         nalloc_size_align_up_checked(record_bytes, page_size, stride);
}

bool nalloc_geometry_layout_chunk_record_checked(
    const nalloc_geometry_layout *layout, nalloc_chunk_id chunk,
    uintptr_t *record) {
  if (layout == NULL || record == NULL || !nalloc_chunk_id_is_valid(chunk) ||
      chunk.value >= layout->geometry.chunk_count || layout->page_size == 0U) {
    return false;
  }
  size_t shard_stride = 0U;
  size_t shard_offset = 0U;
  size_t local_offset = 0U;
  size_t offset = 0U;
  const size_t shard =
      (size_t)(chunk.value / NALLOC_GEOMETRY_CHUNK_RECORD_GROUP);
  const size_t local =
      (size_t)(chunk.value % NALLOC_GEOMETRY_CHUNK_RECORD_GROUP);
  if (layout->usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] <
          NALLOC_GEOMETRY_CHUNK_RECORD_BYTES ||
      !nalloc_geometry_chunk_shard_stride(layout->page_size, &shard_stride) ||
      !nalloc_size_multiply_checked(shard, shard_stride, &shard_offset) ||
      !nalloc_size_multiply_checked(local, NALLOC_GEOMETRY_CHUNK_RECORD_BYTES,
                                    &local_offset) ||
      !nalloc_size_add_checked(shard_offset, local_offset, &offset) ||
      offset > layout->usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] -
                   NALLOC_GEOMETRY_CHUNK_RECORD_BYTES ||
      offset > UINTPTR_MAX ||
      !nalloc_uintptr_add_checked(layout->bases[NALLOC_GEOMETRY_REGION_CHUNK],
                                  (uintptr_t)offset, record)) {
    return false;
  }
  return true;
}

static bool nalloc_uintptr_to_size(uintptr_t value, size_t *result) {
  if (result == NULL ||
      (sizeof(size_t) < sizeof(uintptr_t) && value > (uintptr_t)SIZE_MAX)) {
    return false;
  }
  *result = (size_t)value;
  return true;
}

static NALLOC_NOINLINE NALLOC_COLD bool nalloc_geometry_region_sizes(
    nalloc_geometry_dimensions dimensions, size_t page_size,
    size_t usable_bytes[NALLOC_GEOMETRY_REGION_COUNT]) {
  size_t descriptor_bytes = 0U;
  if (!nalloc_uintptr_to_size(dimensions.window_bytes,
                              &usable_bytes[NALLOC_GEOMETRY_REGION_PAYLOAD]) ||
      !nalloc_uintptr_to_size(dimensions.descriptor_bytes, &descriptor_bytes) ||
      !nalloc_size_align_up_checked(
          descriptor_bytes, page_size,
          &usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR]) ||
      !nalloc_size_multiply_checked(
          (size_t)dimensions.page_count, NALLOC_GEOMETRY_LOCAL_RECORD_BYTES,
          &usable_bytes[NALLOC_GEOMETRY_REGION_LOCAL]) ||
      !nalloc_size_multiply_checked(
          (size_t)dimensions.page_count, NALLOC_GEOMETRY_REMOTE_RECORD_BYTES,
          &usable_bytes[NALLOC_GEOMETRY_REGION_REMOTE]) ||
      !nalloc_size_multiply_checked(
          (size_t)dimensions.page_count, NALLOC_GEOMETRY_RUN_RECORD_BYTES,
          &usable_bytes[NALLOC_GEOMETRY_REGION_RUN])) {
    return false;
  }
  size_t chunk_shard_stride = 0U;
  size_t chunk_shard_count = 0U;
  if (!nalloc_geometry_chunk_shard_stride(page_size, &chunk_shard_stride) ||
      !nalloc_size_add_checked((size_t)dimensions.chunk_count,
                               (size_t)NALLOC_GEOMETRY_CHUNK_RECORD_GROUP - 1U,
                               &chunk_shard_count)) {
    return false;
  }
  chunk_shard_count /= NALLOC_GEOMETRY_CHUNK_RECORD_GROUP;
  if (!nalloc_size_multiply_checked(
          chunk_shard_count, chunk_shard_stride,
          &usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK])) {
    return false;
  }
  for (uint8_t index = NALLOC_GEOMETRY_REGION_LOCAL;
       index < NALLOC_GEOMETRY_REGION_COUNT; ++index) {
    size_t aligned_bytes = 0U;
    if (!nalloc_size_align_up_checked(usable_bytes[index], page_size,
                                      &aligned_bytes)) {
      return false;
    }
    usable_bytes[index] = aligned_bytes;
  }
  return true;
}

static NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_geometry_layout_release_regions(const nalloc_vm_backend *backend,
                                       nalloc_geometry_layout *layout) {
  nalloc_vm_status first_failure = NALLOC_VM_OK;
  for (uint8_t remaining = NALLOC_GEOMETRY_REGION_COUNT; remaining > 0U;
       --remaining) {
    const uint8_t index = (uint8_t)(remaining - 1U);
    if (layout->reservations[index].base == 0U) {
      continue;
    }
    const nalloc_vm_status status =
        nalloc_vm_release(backend, &layout->reservations[index]);
    if (status == NALLOC_VM_OK) {
      layout->bases[index] = 0U;
      layout->usable_bytes[index] = 0U;
    } else if (first_failure == NALLOC_VM_OK) {
      first_failure = status;
    }
  }
  return first_failure;
}

static NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_geometry_layout_reserve_region(const nalloc_vm_backend *backend,
                                      nalloc_geometry_region_kind region_kind,
                                      size_t page_size, size_t alignment,
                                      nalloc_geometry_layout *layout) {
  if (!nalloc_geometry_region_kind_is_valid(region_kind)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  size_t with_leading_guard = 0U;
  size_t reservation_bytes = 0U;
  if (!nalloc_size_add_checked(layout->usable_bytes[region_kind], alignment,
                               &with_leading_guard) ||
      !nalloc_size_add_checked(with_leading_guard, page_size,
                               &reservation_bytes)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  nalloc_vm_region reservation = {0};
  nalloc_vm_status status =
      nalloc_vm_reserve(backend, reservation_bytes, alignment, &reservation);
  uintptr_t usable_base = 0U;
  if (status == NALLOC_VM_OK &&
      (!nalloc_uintptr_add_checked(reservation.base, (uintptr_t)alignment,
                                   &usable_base) ||
       usable_base % alignment != 0U)) {
    status = NALLOC_VM_SYSTEM_ERROR;
  }
  if (status != NALLOC_VM_OK) {
    if (reservation.base != 0U) {
      layout->reservations[region_kind] = reservation;
    }
    return status;
  }
  layout->reservations[region_kind] = reservation;
  layout->bases[region_kind] = usable_base;
  return NALLOC_VM_OK;
}

static NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_geometry_layout_try_profile(const nalloc_vm_backend *backend,
                                   nalloc_geometry_profile profile,
                                   nalloc_vm_info info,
                                   nalloc_geometry_layout *layout) {
  nalloc_geometry_dimensions dimensions;
  if (!nalloc_geometry_dimensions_calculate(profile, info.page_size,
                                            &dimensions) ||
      !nalloc_geometry_region_sizes(dimensions, info.page_size,
                                    layout->usable_bytes)) {
    return NALLOC_VM_UNSUPPORTED;
  }
  layout->page_size = info.page_size;
  size_t chunk_alignment = 0U;
  if (!nalloc_size_multiply_checked(info.page_size, NALLOC_CHUNK_PAGES,
                                    &chunk_alignment)) {
    return NALLOC_VM_UNSUPPORTED;
  }

  nalloc_vm_status operation_status = NALLOC_VM_OK;
  for (uint8_t index = 0U; index < NALLOC_GEOMETRY_REGION_COUNT; ++index) {
    const size_t alignment = index == NALLOC_GEOMETRY_REGION_PAYLOAD
                                 ? chunk_alignment
                                 : info.page_size;
    operation_status = nalloc_geometry_layout_reserve_region(
        backend, index, info.page_size, alignment, layout);
    if (operation_status != NALLOC_VM_OK) {
      break;
    }
  }

  if (operation_status == NALLOC_VM_OK) {
    const nalloc_geometry_config geometry_config = {
        profile,
        info.page_size,
        layout->bases[NALLOC_GEOMETRY_REGION_PAYLOAD],
        layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR],
    };
    if (!nalloc_geometry_configure(geometry_config, &layout->geometry)) {
      operation_status = NALLOC_VM_SYSTEM_ERROR;
    }
  }
  if (operation_status == NALLOC_VM_OK) {
    return NALLOC_VM_OK;
  }

  const nalloc_vm_status cleanup_status =
      nalloc_geometry_layout_release_regions(backend, layout);
  if (cleanup_status != NALLOC_VM_OK) {
    return cleanup_status;
  }
  *layout = (nalloc_geometry_layout){0};
  return operation_status;
}

nalloc_vm_status
nalloc_geometry_layout_bootstrap(const nalloc_vm_backend *backend,
                                 nalloc_geometry_profile preferred_profile,
                                 nalloc_geometry_layout *layout) {
  if (layout == NULL || preferred_profile >= NALLOC_GEOMETRY_PROFILE_COUNT ||
      nalloc_geometry_layout_has_reservations(layout)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  *layout = (nalloc_geometry_layout){0};
  nalloc_vm_info info;
  const nalloc_vm_status query_status = nalloc_vm_query(backend, &info);
  if (query_status != NALLOC_VM_OK) {
    return query_status;
  }

  nalloc_vm_status last_status = NALLOC_VM_OUT_OF_MEMORY;
  for (uint8_t profile = preferred_profile;
       profile < NALLOC_GEOMETRY_PROFILE_COUNT; ++profile) {
    nalloc_geometry_layout candidate = {0};
    last_status =
        nalloc_geometry_layout_try_profile(backend, profile, info, &candidate);
    if (last_status == NALLOC_VM_OK) {
      *layout = candidate;
      return NALLOC_VM_OK;
    }
    if (nalloc_geometry_layout_has_reservations(&candidate)) {
      *layout = candidate;
      return last_status;
    }
    if (last_status != NALLOC_VM_OUT_OF_MEMORY &&
        last_status != NALLOC_VM_SYSTEM_ERROR) {
      return last_status;
    }
  }
  return last_status;
}

nalloc_vm_status
nalloc_geometry_layout_release(const nalloc_vm_backend *backend,
                               nalloc_geometry_layout *layout) {
  if (layout == NULL || !nalloc_geometry_layout_has_reservations(layout)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  layout->geometry = (nalloc_geometry){0};
  const nalloc_vm_status status =
      nalloc_geometry_layout_release_regions(backend, layout);
  if (!nalloc_geometry_layout_has_reservations(layout)) {
    *layout = (nalloc_geometry_layout){0};
  }
  return status;
}
