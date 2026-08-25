#include "nalloc/internal/allocation_runtime.h"

#include "nalloc/internal/large_partition.h"
#include "nalloc/internal/metadata_plane.h"

static nalloc_allocation_result
nalloc_allocation_result_make(nalloc_allocation_outcome outcome,
                              nalloc_vm_status operation_status) {
  return (nalloc_allocation_result){outcome, operation_status};
}

static nalloc_allocation_result
nalloc_allocation_small_result(nalloc_small_result result) {
  switch (result.outcome) {
  case NALLOC_SMALL_OK:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK,
                                         result.operation_status);
  case NALLOC_SMALL_UNSUPPORTED_SIZE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         result.operation_status);
  case NALLOC_SMALL_UNAVAILABLE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNAVAILABLE,
                                         result.operation_status);
  case NALLOC_SMALL_RETRYABLE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_RETRYABLE,
                                         result.operation_status);
  case NALLOC_SMALL_QUARANTINED:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_QUARANTINED,
                                         result.operation_status);
  case NALLOC_SMALL_FAILED:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_FAILED,
                                         result.operation_status);
  default:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         result.operation_status);
  }
}

static nalloc_allocation_result
nalloc_allocation_medium_result(nalloc_medium_result result) {
  switch (result.outcome) {
  case NALLOC_MEDIUM_OK:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK,
                                         result.operation_status);
  case NALLOC_MEDIUM_UNSUPPORTED_SIZE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         result.operation_status);
  case NALLOC_MEDIUM_UNAVAILABLE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNAVAILABLE,
                                         result.operation_status);
  case NALLOC_MEDIUM_RETRYABLE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_RETRYABLE,
                                         result.operation_status);
  case NALLOC_MEDIUM_QUARANTINED:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_QUARANTINED,
                                         result.operation_status);
  case NALLOC_MEDIUM_FAILED:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_FAILED,
                                         result.operation_status);
  default:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         result.operation_status);
  }
}

static nalloc_allocation_result
nalloc_allocation_large_result(nalloc_large_result result) {
  switch (result.outcome) {
  case NALLOC_LARGE_OK:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK,
                                         result.operation_status);
  case NALLOC_LARGE_UNSUPPORTED_SIZE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         result.operation_status);
  case NALLOC_LARGE_UNAVAILABLE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNAVAILABLE,
                                         result.operation_status);
  case NALLOC_LARGE_RETRYABLE:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_RETRYABLE,
                                         result.operation_status);
  case NALLOC_LARGE_QUARANTINED:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_QUARANTINED,
                                         result.operation_status);
  case NALLOC_LARGE_FAILED:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_FAILED,
                                         result.operation_status);
  default:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         result.operation_status);
  }
}

bool nalloc_allocation_runtime_is_canonical(
    const nalloc_allocation_runtime *runtime) {
  return runtime != NULL && nalloc_small_runtime_is_canonical(runtime->small) &&
         nalloc_medium_runtime_is_canonical(runtime->medium) &&
         nalloc_large_runtime_is_canonical(runtime->large) &&
         nalloc_allocation_policy_record_is_canonical(runtime->policy) &&
         runtime->small->layout == runtime->medium->layout &&
         runtime->small->layout == runtime->large->layout &&
         runtime->small->pool == runtime->medium->pool &&
         runtime->small->backend == runtime->medium->backend &&
         runtime->small->backend == runtime->large->backend;
}

static nalloc_allocation_result
nalloc_allocation_allocate_large(const nalloc_allocation_runtime *runtime,
                                 nalloc_small_thread *thread, size_t size,
                                 size_t alignment, uintptr_t *address) {
  nalloc_large_zone_id zone = nalloc_large_zone_id_invalid();
  uint16_t group_count = 0U;
  if (!nalloc_large_zone_map_checked(size, alignment, &zone)) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         NALLOC_VM_OK);
  }
  if (!nalloc_large_partition_group_count_checked(
          runtime->large->layout->geometry.profile, zone, &group_count) ||
      group_count == 0U) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_QUARANTINED,
                                         NALLOC_VM_OK);
  }
  const uint32_t owner = thread->domain.arena.owner.value;
  const nalloc_large_group_id group =
      nalloc_large_group_id_make((uint16_t)(owner % group_count));
  const uint32_t mixed = owner ^ (owner >> UINT32_C(16));
  const nalloc_extent_id extent = nalloc_extent_id_make(
      (uint16_t)(mixed % NALLOC_LARGE_ZONE_GROUP_CAPACITY));
  return nalloc_allocation_large_result(
      nalloc_large_allocate(runtime->large, thread->domain.arena.owner, group,
                            extent, size, alignment, address));
}

nalloc_allocation_result
nalloc_allocation_allocate_slow(const nalloc_allocation_runtime *runtime,
                                nalloc_small_thread *thread,
                                nalloc_allocation_route route, size_t size,
                                size_t alignment, uintptr_t *address) {
  switch (route.regime) {
  case NALLOC_ALLOCATION_SMALL:
    return nalloc_allocation_small_result(
        nalloc_small_allocate_refill_class_unchecked(
            runtime->small, thread, route.size_class, address));
  case NALLOC_ALLOCATION_MEDIUM:
    return nalloc_allocation_medium_result(nalloc_medium_allocate(
        runtime->medium, &thread->domain, thread->next_group,
        thread->next_local, size, address));
  case NALLOC_ALLOCATION_LARGE:
    return nalloc_allocation_allocate_large(runtime, thread, size, alignment,
                                            address);
  default:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
}

/* Runtime allocation parameters deliberately retain the public size/alignment
 * shape; regime free routing deliberately retains address/kind as compact
 * values. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_allocation_result
nalloc_allocation_allocate_checked(const nalloc_allocation_runtime *runtime,
                                   nalloc_small_thread *thread, size_t size,
                                   size_t alignment, uintptr_t *address) {
  const size_t effective_size = size == 0U ? 1U : size;
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_small_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_SMALL_THREAD_REGISTERED ||
      !nalloc_size_is_power_of_two(alignment)) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         NALLOC_VM_OK);
  }
  return nalloc_allocation_allocate_unchecked(runtime, thread, effective_size,
                                              alignment, address);
}

static bool
nalloc_allocation_descriptor_read(const nalloc_geometry_layout *layout,
                                  uintptr_t address,
                                  nalloc_page_descriptor *descriptor) {
  nalloc_page_id page = nalloc_page_id_invalid();
  uintptr_t descriptor_address = 0U;
  if (layout == NULL || descriptor == NULL ||
      !nalloc_geometry_page_id_checked(&layout->geometry, address, &page) ||
      !nalloc_geometry_descriptor_checked(&layout->geometry, page,
                                          &descriptor_address) ||
      !nalloc_metadata_page_is_ready(layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR,
                                     descriptor_address)) {
    return false;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *descriptor = *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}

static nalloc_allocation_result nalloc_allocation_deallocate_kind(
    const nalloc_allocation_runtime *runtime, nalloc_small_thread *thread,
    uintptr_t address, nalloc_page_kind kind, bool checked) {
  switch (kind) {
  case NALLOC_PAGE_KIND_SLAB:
    if (checked &&
        !nalloc_small_deallocate_checked(runtime->small, thread, address)) {
      return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                           NALLOC_VM_INVALID_ARGUMENT);
    }
    if (!checked) {
      nalloc_small_deallocate_routed_unchecked(thread, runtime->small->layout,
                                               address);
    }
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  case NALLOC_PAGE_KIND_PAGE_RUN:
    return nalloc_allocation_medium_result(
        nalloc_medium_deallocate(runtime->medium, &thread->domain, address));
  case NALLOC_PAGE_KIND_LARGE:
    return nalloc_allocation_large_result(
        nalloc_large_deallocate(runtime->large, address));
  default:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_allocation_result
nalloc_allocation_deallocate_unchecked(const nalloc_allocation_runtime *runtime,
                                       nalloc_small_thread *thread,
                                       uintptr_t address) {
  if (address == 0U) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  const nalloc_page_id page = nalloc_geometry_page_id_unchecked(
      &runtime->small->layout->geometry, address);
  const uintptr_t descriptor_address = nalloc_geometry_descriptor_unchecked(
      &runtime->small->layout->geometry, page);
  // Descriptor publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_allocation_deallocate_kind(
      runtime, thread, address, nalloc_page_descriptor_kind(descriptor), false);
}

nalloc_allocation_result
nalloc_allocation_deallocate_checked(const nalloc_allocation_runtime *runtime,
                                     nalloc_small_thread *thread,
                                     uintptr_t address) {
  if (!nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_small_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_SMALL_THREAD_REGISTERED) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (address == 0U) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (!nalloc_allocation_descriptor_read(runtime->small->layout, address,
                                         &descriptor)) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  return nalloc_allocation_deallocate_kind(
      runtime, thread, address, nalloc_page_descriptor_kind(descriptor), true);
}

bool nalloc_allocation_usable_size_checked(
    const nalloc_allocation_runtime *runtime, uintptr_t address,
    size_t *usable_size) {
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (usable_size == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      address == 0U ||
      !nalloc_allocation_descriptor_read(runtime->small->layout, address,
                                         &descriptor)) {
    return false;
  }
  switch (nalloc_page_descriptor_kind(descriptor)) {
  case NALLOC_PAGE_KIND_SLAB:
    return nalloc_slab_usable_size_checked(runtime->small->layout, address,
                                           usable_size);
  case NALLOC_PAGE_KIND_PAGE_RUN:
    return nalloc_medium_usable_size(runtime->medium, address, usable_size);
  case NALLOC_PAGE_KIND_LARGE:
    return nalloc_large_usable_size(runtime->large, address, usable_size);
  default:
    return false;
  }
}
