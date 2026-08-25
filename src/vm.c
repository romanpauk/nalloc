#include "nalloc/internal/vm.h"

bool nalloc_vm_backend_is_complete(const nalloc_vm_backend *backend) {
  return backend != NULL && backend->query != NULL &&
         backend->reserve != NULL && backend->commit != NULL &&
         backend->decommit != NULL && backend->discard != NULL &&
         backend->protect != NULL && backend->release != NULL &&
         backend->advise_huge != NULL;
}

static bool nalloc_vm_range_is_valid(uintptr_t address, size_t bytes) {
  uintptr_t end = 0U;
  return address != 0U && bytes != 0U &&
         nalloc_uintptr_range_end_checked(address, bytes, &end);
}

static bool nalloc_vm_info_is_canonical(nalloc_vm_info info) {
  const uint32_t known_capabilities = NALLOC_VM_CAP_LAZY_DISCARD |
                                      NALLOC_VM_CAP_HUGE_PAGE_QUERY |
                                      NALLOC_VM_CAP_HUGE_PAGE_ADVISE;
  const bool huge_page_is_reported =
      (info.capabilities & NALLOC_VM_CAP_HUGE_PAGE_QUERY) != 0U;
  const bool huge_page_advice_is_reported =
      (info.capabilities & NALLOC_VM_CAP_HUGE_PAGE_ADVISE) != 0U;
  const bool huge_page_is_valid =
      huge_page_is_reported
          ? nalloc_size_is_power_of_two(info.huge_page_size) &&
                info.huge_page_size > info.page_size
          : info.huge_page_size == 0U;
  return nalloc_size_is_power_of_two(info.page_size) &&
         nalloc_size_is_power_of_two(info.allocation_granularity) &&
         info.allocation_granularity >= info.page_size &&
         info.allocation_granularity % info.page_size == 0U &&
         (info.capabilities & ~known_capabilities) == 0U &&
         huge_page_is_valid &&
         (!huge_page_advice_is_reported || huge_page_is_reported);
}

nalloc_vm_status nalloc_vm_query(const nalloc_vm_backend *backend,
                                 nalloc_vm_info *info) {
  if (!nalloc_vm_backend_is_complete(backend) || info == NULL) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  nalloc_vm_info candidate = {0};
  const nalloc_vm_status status = backend->query(backend->context, &candidate);
  if (status != NALLOC_VM_OK) {
    return status;
  }
  if (!nalloc_vm_info_is_canonical(candidate)) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  *info = candidate;
  return NALLOC_VM_OK;
}

nalloc_vm_status nalloc_vm_reserve(const nalloc_vm_backend *backend,
                                   size_t bytes, size_t alignment,
                                   nalloc_vm_region *region) {
  if (!nalloc_vm_backend_is_complete(backend) || bytes == 0U ||
      !nalloc_size_is_power_of_two(alignment) || region == NULL) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  return backend->reserve(backend->context, bytes, alignment, region);
}

nalloc_vm_status nalloc_vm_commit(const nalloc_vm_backend *backend,
                                  uintptr_t address, size_t bytes) {
  if (!nalloc_vm_backend_is_complete(backend) ||
      !nalloc_vm_range_is_valid(address, bytes)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  return backend->commit(backend->context, address, bytes);
}

nalloc_vm_status nalloc_vm_decommit(const nalloc_vm_backend *backend,
                                    uintptr_t address, size_t bytes) {
  if (!nalloc_vm_backend_is_complete(backend) ||
      !nalloc_vm_range_is_valid(address, bytes)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  return backend->decommit(backend->context, address, bytes);
}

nalloc_vm_status nalloc_vm_discard(const nalloc_vm_backend *backend,
                                   uintptr_t address, size_t bytes) {
  if (!nalloc_vm_backend_is_complete(backend) ||
      !nalloc_vm_range_is_valid(address, bytes)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  return backend->discard(backend->context, address, bytes);
}

nalloc_vm_status nalloc_vm_protect(const nalloc_vm_backend *backend,
                                   uintptr_t address, size_t bytes,
                                   nalloc_vm_access access) {
  if (!nalloc_vm_backend_is_complete(backend) ||
      !nalloc_vm_range_is_valid(address, bytes) ||
      (access != NALLOC_VM_ACCESS_NONE && access != NALLOC_VM_ACCESS_READ &&
       access != NALLOC_VM_ACCESS_READ_WRITE)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  return backend->protect(backend->context, address, bytes, access);
}

nalloc_vm_status nalloc_vm_release(const nalloc_vm_backend *backend,
                                   nalloc_vm_region *region) {
  if (!nalloc_vm_backend_is_complete(backend) || region == NULL ||
      !nalloc_vm_range_is_valid(region->base, region->bytes)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const nalloc_vm_status status = backend->release(backend->context, *region);
  if (status == NALLOC_VM_OK) {
    *region = (nalloc_vm_region){0};
  }
  return status;
}

nalloc_vm_status nalloc_vm_advise_huge(const nalloc_vm_backend *backend,
                                       uintptr_t address, size_t bytes,
                                       nalloc_vm_huge_page_mode mode) {
  if (!nalloc_vm_backend_is_complete(backend) ||
      !nalloc_vm_range_is_valid(address, bytes) ||
      (mode != NALLOC_VM_HUGE_PAGE_PREFER &&
       mode != NALLOC_VM_HUGE_PAGE_AVOID)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  return backend->advise_huge(backend->context, address, bytes, mode);
}

bool nalloc_vm_huge_page_range_checked(uintptr_t address, size_t bytes,
                                       size_t huge_page_size,
                                       nalloc_vm_region *interior) {
  uintptr_t end = 0U;
  uintptr_t aligned_begin = 0U;
  if (interior == NULL || address == 0U || bytes == 0U ||
      !nalloc_size_is_power_of_two(huge_page_size) ||
      !nalloc_uintptr_range_end_checked(address, bytes, &end) ||
      !nalloc_uintptr_align_up_checked(address, huge_page_size,
                                       &aligned_begin)) {
    return false;
  }
  const uintptr_t mask = (uintptr_t)huge_page_size - (uintptr_t)1U;
  const uintptr_t aligned_end = end & ~mask;
  if (aligned_begin >= aligned_end) {
    return false;
  }
  const uintptr_t interior_bytes = aligned_end - aligned_begin;
  if (interior_bytes > SIZE_MAX) {
    return false;
  }
  *interior = (nalloc_vm_region){aligned_begin, (size_t)interior_bytes};
  return true;
}
