#include "nalloc/internal/allocation_runtime.h"

#include <string.h>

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
         runtime->small->large == runtime->large &&
         runtime->small->pool == runtime->medium->pool &&
         runtime->small->backend == runtime->medium->backend &&
         runtime->small->backend == runtime->large->backend;
}

nalloc_retention_result nalloc_allocation_reclaim_owner_checked(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    const nalloc_retention_policy *policy) {
  if (!nalloc_retention_policy_is_canonical(policy) ||
      !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    nalloc_retention_result invalid = {0};
    invalid.outcome = NALLOC_RETENTION_INVALID;
    invalid.operation_status = NALLOC_VM_INVALID_ARGUMENT;
    return invalid;
  }
  return nalloc_retention_reclaim_owner(policy, &thread->domain.arena,
                                        runtime->small->layout,
                                        runtime->small->backend);
}

static nalloc_allocation_result nalloc_allocation_allocate_large(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    uint32_t page_count, size_t size, size_t alignment, uintptr_t *address) {
  return nalloc_allocation_large_result(nalloc_large_run_allocate_transition(
      runtime->large, thread->domain.arena.owner, &thread->large_active,
      page_count, size, alignment, address));
}

nalloc_allocation_result
nalloc_allocation_allocate_slow(const nalloc_allocation_runtime *runtime,
                                nalloc_thread *thread,
                                nalloc_allocation_route route, size_t size,
                                size_t alignment, uintptr_t *address) {
  switch (route.regime) {
  case NALLOC_ALLOCATION_SMALL:
    return nalloc_allocation_small_result(
        nalloc_small_allocate_refill_class_unchecked(
            runtime->small, thread, route.size_class, address));
  case NALLOC_ALLOCATION_MEDIUM:
    return nalloc_allocation_medium_result(
        nalloc_medium_allocate_prepared_transition(
            runtime->medium, &thread->domain, &thread->medium_active,
            thread->next_group, thread->next_local, (uint16_t)route.page_count,
            size, address));
  case NALLOC_ALLOCATION_LARGE:
    return nalloc_allocation_allocate_large(runtime, thread, route.page_count,
                                            size, alignment, address);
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
nalloc_allocation_allocate_registered(const nalloc_allocation_runtime *runtime,
                                      nalloc_thread *thread, size_t size,
                                      size_t alignment, uintptr_t *address) {
  return nalloc_allocation_allocate_unchecked(runtime, thread, size, alignment,
                                              address);
}

nalloc_allocation_result
nalloc_allocation_allocate_checked(const nalloc_allocation_runtime *runtime,
                                   nalloc_thread *thread, size_t size,
                                   size_t alignment, uintptr_t *address) {
  const size_t effective_size = size == 0U ? 1U : size;
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED ||
      !nalloc_size_is_power_of_two(alignment)) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         NALLOC_VM_OK);
  }
  return nalloc_allocation_allocate_registered(runtime, thread, effective_size,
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

static nalloc_allocation_result
nalloc_allocation_deallocate_kind(const nalloc_allocation_runtime *runtime,
                                  nalloc_thread *thread, uintptr_t address,
                                  nalloc_page_kind kind, bool checked) {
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
  case NALLOC_PAGE_KIND_PREPARED_RUN:
    if (checked) {
      const nalloc_page_id page = nalloc_geometry_page_id_unchecked(
          &runtime->small->layout->geometry, address);
      if (nalloc_geometry_chunk_id_unchecked(page).value <
          runtime->small->layout->ordinary_chunk_count) {
        return nalloc_allocation_medium_result(
            nalloc_medium_prepared_deallocate_checked(
                runtime->medium, &thread->domain, address));
      }
      return nalloc_allocation_large_result(nalloc_large_run_deallocate_checked(
          runtime->large, thread->domain.arena.owner, address));
    }
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  default:
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_allocation_result nalloc_allocation_deallocate_page_unchecked(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    uintptr_t address, nalloc_page_id page) {
  const uintptr_t descriptor_address = nalloc_geometry_descriptor_unchecked(
      &runtime->small->layout->geometry, page);
  // Descriptor publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  if (nalloc_page_descriptor_kind(descriptor) == NALLOC_PAGE_KIND_SLAB) {
    nalloc_small_deallocate_described_unchecked(thread, runtime->small->layout,
                                                address, page, descriptor);
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  if (nalloc_page_descriptor_kind(descriptor) ==
      NALLOC_PAGE_KIND_PREPARED_RUN) {
    if (nalloc_geometry_chunk_id_unchecked(page).value <
        runtime->small->layout->ordinary_chunk_count) {
      nalloc_medium_prepared_deallocate_described_unchecked(
          runtime->medium->layout, thread->domain.arena.owner,
          &thread->medium_active, page, descriptor);
    } else {
      nalloc_large_run_deallocate_described_unchecked(
          runtime->large->layout, thread->domain.arena.owner,
          &thread->large_active, page, descriptor);
    }
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  return nalloc_allocation_deallocate_kind(
      runtime, thread, address, nalloc_page_descriptor_kind(descriptor), false);
}

nalloc_allocation_result
nalloc_allocation_deallocate_unchecked(const nalloc_allocation_runtime *runtime,
                                       nalloc_thread *thread,
                                       uintptr_t address) {
  if (address == 0U) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }
  const nalloc_page_id page = nalloc_geometry_page_id_unchecked(
      &runtime->small->layout->geometry, address);
  return nalloc_allocation_deallocate_page_unchecked(runtime, thread, address,
                                                     page);
}

nalloc_allocation_result
nalloc_allocation_deallocate_checked(const nalloc_allocation_runtime *runtime,
                                     nalloc_thread *thread, uintptr_t address) {
  if (!nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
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

static bool
nalloc_allocation_inspect_checked(const nalloc_allocation_runtime *runtime,
                                  uintptr_t address, size_t *usable_size,
                                  bool *fresh_zero_at_publication) {
  nalloc_page_descriptor descriptor = nalloc_page_descriptor_unused();
  if (usable_size == NULL || fresh_zero_at_publication == NULL ||
      !nalloc_allocation_runtime_is_canonical(runtime) || address == 0U ||
      !nalloc_allocation_descriptor_read(runtime->small->layout, address,
                                         &descriptor)) {
    return false;
  }
  size_t candidate_size = 0U;
  bool candidate_zero = false;
  switch (nalloc_page_descriptor_kind(descriptor)) {
  case NALLOC_PAGE_KIND_SLAB:
    if (!nalloc_slab_usable_size_checked(runtime->small->layout, address,
                                         &candidate_size)) {
      return false;
    }
    break;
  case NALLOC_PAGE_KIND_PREPARED_RUN:
    if (nalloc_geometry_chunk_id_unchecked(
            nalloc_geometry_page_id_unchecked(&runtime->small->layout->geometry,
                                              address))
            .value < runtime->small->layout->ordinary_chunk_count) {
      if (!nalloc_medium_prepared_usable_size(runtime->medium, address,
                                              &candidate_size)) {
        return false;
      }
    } else if (!nalloc_large_run_usable_size(runtime->large, address,
                                             &candidate_size)) {
      return false;
    }
    /* Container publication can prove the initial physical lifetime zero, but
     * not that an individually reused cell remains zero. */
    candidate_zero = false;
    break;
  default:
    return false;
  }
  *usable_size = candidate_size;
  *fresh_zero_at_publication = candidate_zero;
  return true;
}

bool nalloc_allocation_usable_size_checked(
    const nalloc_allocation_runtime *runtime, uintptr_t address,
    size_t *usable_size) {
  bool fresh_zero_at_publication = false;
  return nalloc_allocation_inspect_checked(runtime, address, usable_size,
                                           &fresh_zero_at_publication);
}

static nalloc_allocation_result
nalloc_allocation_rollback_unpublished(const nalloc_allocation_runtime *runtime,
                                       nalloc_thread *thread, uintptr_t address,
                                       nalloc_allocation_result intended) {
  const nalloc_allocation_result rolled_back =
      nalloc_allocation_deallocate_checked(runtime, thread, address);
  return rolled_back.outcome == NALLOC_DISPATCH_OK ? intended : rolled_back;
}

static bool
nalloc_allocation_fresh_zero_unchecked(const nalloc_allocation_runtime *runtime,
                                       uintptr_t address,
                                       bool *fresh_zero_at_publication) {
  const nalloc_page_id page = nalloc_geometry_page_id_unchecked(
      &runtime->small->layout->geometry, address);
  const uintptr_t descriptor_address = nalloc_geometry_descriptor_unchecked(
      &runtime->small->layout->geometry, page);
  // Successful allocation publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_page_kind kind = nalloc_page_descriptor_kind(descriptor);
  if (kind == NALLOC_PAGE_KIND_SLAB) {
    *fresh_zero_at_publication = false;
    return true;
  }
  if (kind == NALLOC_PAGE_KIND_PREPARED_RUN) {
    *fresh_zero_at_publication = false;
    return true;
  }
  return false;
}

nalloc_allocation_result
nalloc_allocation_calloc_unchecked(const nalloc_allocation_runtime *runtime,
                                   nalloc_thread *thread, size_t count,
                                   size_t size, uintptr_t *address) {
  size_t bytes = 0U;
  if (address == NULL) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (!nalloc_size_multiply_checked(count, size, &bytes)) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         NALLOC_VM_OUT_OF_MEMORY);
  }
  const size_t effective_size = bytes == 0U ? 1U : bytes;
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         NALLOC_VM_OK);
  }
  uintptr_t allocated = 0U;
  const nalloc_allocation_result result = nalloc_allocation_allocate_registered(
      runtime, thread, effective_size, NALLOC_SIZE_CLASS_MIN_ALIGNMENT,
      &allocated);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    return result;
  }

  bool fresh_zero_at_publication = false;
  if (!nalloc_allocation_fresh_zero_unchecked(runtime, allocated,
                                              &fresh_zero_at_publication)) {
    return nalloc_allocation_rollback_unpublished(
        runtime, thread, allocated,
        nalloc_allocation_result_make(NALLOC_DISPATCH_QUARANTINED,
                                      NALLOC_VM_OK));
  }
  if (!fresh_zero_at_publication) {
    // This is user-visible calloc behavior, never allocator bookkeeping.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    (void)memset((void *)allocated, 0, effective_size);
    // NOLINTEND(performance-no-int-to-ptr)
  }
  *address = allocated;
  return result;
}

nalloc_allocation_result
nalloc_allocation_calloc_checked(const nalloc_allocation_runtime *runtime,
                                 nalloc_thread *thread, size_t count,
                                 size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  return nalloc_allocation_calloc_unchecked(runtime, thread, count, size,
                                            address);
}

/* Alignment and size deliberately retain the standard aligned-allocation
 * order. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_allocation_result nalloc_allocation_aligned_alloc_unchecked(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t alignment, size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_size_is_power_of_two(alignment) ||
      (size & (alignment - 1U)) != 0U) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  const size_t effective_size = size == 0U ? 1U : size;
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         NALLOC_VM_OK);
  }
  return nalloc_allocation_allocate_registered(runtime, thread, effective_size,
                                               alignment, address);
}

nalloc_allocation_result nalloc_allocation_posix_memalign_unchecked(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t alignment, size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_size_is_power_of_two(alignment) ||
      alignment % sizeof(void *) != 0U) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  const size_t effective_size = size == 0U ? 1U : size;
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         NALLOC_VM_OK);
  }
  return nalloc_allocation_allocate_registered(runtime, thread, effective_size,
                                               alignment, address);
}

nalloc_allocation_result nalloc_allocation_aligned_alloc_checked(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t alignment, size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  return nalloc_allocation_aligned_alloc_unchecked(runtime, thread, alignment,
                                                   size, address);
}

nalloc_allocation_result nalloc_allocation_posix_memalign_checked(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    size_t alignment, size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  return nalloc_allocation_posix_memalign_unchecked(runtime, thread, alignment,
                                                    size, address);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static bool nalloc_allocation_usable_size_unchecked(
    const nalloc_allocation_runtime *runtime, uintptr_t address,
    size_t *usable_size) {
  const nalloc_page_id page = nalloc_geometry_page_id_unchecked(
      &runtime->small->layout->geometry, address);
  const uintptr_t descriptor_address = nalloc_geometry_descriptor_unchecked(
      &runtime->small->layout->geometry, page);
  // Valid live-pointer publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  switch (nalloc_page_descriptor_kind(descriptor)) {
  case NALLOC_PAGE_KIND_SLAB:
    *usable_size = nalloc_size_class_size(nalloc_size_class_record_for(
        nalloc_page_descriptor_slab_class(descriptor)));
    return true;
  case NALLOC_PAGE_KIND_PREPARED_RUN:
    *usable_size =
        (size_t)nalloc_page_descriptor_prepared_run_page_count(descriptor) *
        runtime->small->layout->page_size;
    return true;
  default:
    return false;
  }
}

/* Realloc deliberately retains the standard pointer/size/output shape. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_allocation_result nalloc_allocation_reallocate_unchecked(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    uintptr_t old_address, size_t size, uintptr_t *address) {
  if (address == NULL) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (old_address == 0U) {
    const size_t effective_size = size == 0U ? 1U : size;
    return nalloc_allocation_allocate_registered(
        runtime, thread, effective_size, NALLOC_SIZE_CLASS_MIN_ALIGNMENT,
        address);
  }
  if (size == 0U) {
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate_unchecked(runtime, thread, old_address);
    if (freed.outcome == NALLOC_DISPATCH_OK) {
      *address = 0U;
    }
    return freed;
  }
  if (size > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_UNSUPPORTED,
                                         NALLOC_VM_OK);
  }

  size_t old_usable_size = 0U;
  if (!nalloc_allocation_usable_size_unchecked(runtime, old_address,
                                               &old_usable_size)) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (size <= old_usable_size) {
    *address = old_address;
    return nalloc_allocation_result_make(NALLOC_DISPATCH_OK, NALLOC_VM_OK);
  }

  uintptr_t allocated = 0U;
  const nalloc_allocation_result allocated_result =
      nalloc_allocation_allocate_registered(
          runtime, thread, size, NALLOC_SIZE_CLASS_MIN_ALIGNMENT, &allocated);
  if (allocated_result.outcome != NALLOC_DISPATCH_OK) {
    return allocated_result;
  }
  // Distinct simultaneous live allocations cannot overlap. Copying payload is
  // the user-visible realloc operation, not allocator bookkeeping.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  (void)memcpy((void *)allocated, (const void *)old_address, old_usable_size);
  // NOLINTEND(performance-no-int-to-ptr)

  const nalloc_allocation_result freed =
      nalloc_allocation_deallocate_unchecked(runtime, thread, old_address);
  if (freed.outcome != NALLOC_DISPATCH_OK) {
    return nalloc_allocation_rollback_unpublished(runtime, thread, allocated,
                                                  freed);
  }
  *address = allocated;
  return allocated_result;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

/* Realloc deliberately retains the standard pointer/size/output shape. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_allocation_result nalloc_allocation_reallocate_checked(
    const nalloc_allocation_runtime *runtime, nalloc_thread *thread,
    uintptr_t old_address, size_t size, uintptr_t *address) {
  if (address == NULL || !nalloc_allocation_runtime_is_canonical(runtime) ||
      !nalloc_thread_is_canonical(runtime->small, thread) ||
      thread->state != NALLOC_THREAD_REGISTERED) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (old_address == 0U) {
    return nalloc_allocation_reallocate_unchecked(runtime, thread, old_address,
                                                  size, address);
  }
  if (size == 0U) {
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate_checked(runtime, thread, old_address);
    if (freed.outcome == NALLOC_DISPATCH_OK) {
      *address = 0U;
    }
    return freed;
  }

  size_t old_usable_size = 0U;
  bool fresh_zero_at_publication = false;
  if (!nalloc_allocation_inspect_checked(runtime, old_address, &old_usable_size,
                                         &fresh_zero_at_publication)) {
    return nalloc_allocation_result_make(NALLOC_DISPATCH_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  (void)old_usable_size;
  return nalloc_allocation_reallocate_unchecked(runtime, thread, old_address,
                                                size, address);
}
// NOLINTEND(bugprone-easily-swappable-parameters)
