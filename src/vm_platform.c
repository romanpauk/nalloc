#include "nalloc/internal/vm.h"

#include <errno.h>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#if defined(__linux__)
#include <fcntl.h>
#endif
#endif

/* Integer addresses are the core representation; OS calls are the cast edge. */
// NOLINTBEGIN(performance-no-int-to-ptr)

#if defined(_WIN32)

static nalloc_vm_status nalloc_vm_status_from_windows_error(DWORD error) {
  return error == ERROR_NOT_ENOUGH_MEMORY || error == ERROR_COMMITMENT_LIMIT
             ? NALLOC_VM_OUT_OF_MEMORY
             : NALLOC_VM_SYSTEM_ERROR;
}

static nalloc_vm_status nalloc_platform_query(void *context,
                                              nalloc_vm_info *info) {
  (void)context;
  SYSTEM_INFO system_info;
  GetSystemInfo(&system_info);
  const size_t huge_page_size = (size_t)GetLargePageMinimum();
  *info = (nalloc_vm_info){
      (size_t)system_info.dwPageSize,
      (size_t)system_info.dwAllocationGranularity,
      huge_page_size,
      NALLOC_VM_CAP_LAZY_DISCARD |
          (huge_page_size != 0U ? NALLOC_VM_CAP_HUGE_PAGE_QUERY : 0U),
  };
  return NALLOC_VM_OK;
}

static nalloc_vm_status nalloc_platform_reserve(void *context, size_t bytes,
                                                size_t alignment,
                                                nalloc_vm_region *region) {
  (void)context;
  nalloc_vm_info info;
  (void)nalloc_platform_query(NULL, &info);
  if (bytes % info.page_size != 0U || alignment < info.page_size) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  size_t total = 0U;
  if (!nalloc_size_add_checked(bytes, alignment, &total)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  for (unsigned int attempt = 0U; attempt < 8U; ++attempt) {
    void *raw = VirtualAlloc(NULL, total, MEM_RESERVE, PAGE_NOACCESS);
    if (raw == NULL) {
      return nalloc_vm_status_from_windows_error(GetLastError());
    }
    uintptr_t aligned = 0U;
    const bool alignment_ok =
        nalloc_uintptr_align_up_checked((uintptr_t)raw, alignment, &aligned);
    (void)VirtualFree(raw, 0U, MEM_RELEASE);
    if (!alignment_ok) {
      return NALLOC_VM_INVALID_ARGUMENT;
    }
    void *exact =
        VirtualAlloc((void *)aligned, bytes, MEM_RESERVE, PAGE_NOACCESS);
    if (exact != NULL) {
      *region = (nalloc_vm_region){(uintptr_t)exact, bytes};
      return NALLOC_VM_OK;
    }
  }
  return nalloc_vm_status_from_windows_error(GetLastError());
}

static nalloc_vm_status nalloc_platform_commit(void *context, uintptr_t address,
                                               size_t bytes) {
  (void)context;
  void *result =
      VirtualAlloc((void *)address, bytes, MEM_COMMIT, PAGE_READWRITE);
  return result != NULL ? NALLOC_VM_OK
                        : nalloc_vm_status_from_windows_error(GetLastError());
}

static nalloc_vm_status
nalloc_platform_decommit(void *context, uintptr_t address, size_t bytes) {
  (void)context;
  return VirtualFree((void *)address, bytes, MEM_DECOMMIT) != 0
             ? NALLOC_VM_OK
             : nalloc_vm_status_from_windows_error(GetLastError());
}

static nalloc_vm_status
nalloc_platform_discard(void *context, uintptr_t address, size_t bytes) {
  (void)context;
  void *result =
      VirtualAlloc((void *)address, bytes, MEM_RESET, PAGE_READWRITE);
  return result != NULL ? NALLOC_VM_OK
                        : nalloc_vm_status_from_windows_error(GetLastError());
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status nalloc_platform_protect(void *context,
                                                uintptr_t address, size_t bytes,
                                                nalloc_vm_access access) {
  (void)context;
  DWORD protection = PAGE_NOACCESS;
  if (access == NALLOC_VM_ACCESS_READ) {
    protection = PAGE_READONLY;
  } else if (access == NALLOC_VM_ACCESS_READ_WRITE) {
    protection = PAGE_READWRITE;
  }
  DWORD previous = 0U;
  return VirtualProtect((void *)address, bytes, protection, &previous) != 0
             ? NALLOC_VM_OK
             : nalloc_vm_status_from_windows_error(GetLastError());
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static nalloc_vm_status nalloc_platform_release(void *context,
                                                nalloc_vm_region region) {
  (void)context;
  return VirtualFree((void *)region.base, 0U, MEM_RELEASE) != 0
             ? NALLOC_VM_OK
             : nalloc_vm_status_from_windows_error(GetLastError());
}

/* Callback shape is fixed by nalloc_vm_huge_page_fn. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status
nalloc_platform_advise_huge(void *context, uintptr_t address, size_t bytes,
                            nalloc_vm_huge_page_mode mode) {
  (void)context;
  (void)address;
  (void)bytes;
  (void)mode;
  return NALLOC_VM_UNSUPPORTED;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

#elif defined(__unix__) || defined(__APPLE__)

static nalloc_vm_status nalloc_vm_status_from_errno(int error) {
  return error == ENOMEM ? NALLOC_VM_OUT_OF_MEMORY : NALLOC_VM_SYSTEM_ERROR;
}

#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif

static size_t nalloc_posix_page_size(void) {
  const long page_size = sysconf(_SC_PAGESIZE);
  return page_size > 0 ? (size_t)page_size : 0U;
}

#if defined(__linux__)
static size_t nalloc_linux_thp_size(void) {
  const int descriptor =
      open("/sys/kernel/mm/transparent_hugepage/hpage_pmd_size", O_RDONLY);
  if (descriptor < 0) {
    return 0U;
  }
  char buffer[32];
  const ssize_t count = read(descriptor, buffer, sizeof(buffer));
  (void)close(descriptor);
  if (count <= 0) {
    return 0U;
  }
  size_t value = 0U;
  for (ssize_t index = 0; index < count; ++index) {
    const char character = buffer[index];
    if (character == '\n') {
      break;
    }
    if (character < '0' || character > '9' ||
        value > (SIZE_MAX - (size_t)(character - '0')) / 10U) {
      return 0U;
    }
    value = value * 10U + (size_t)(character - '0');
  }
  return nalloc_size_is_power_of_two(value) ? value : 0U;
}
#endif

static nalloc_vm_status nalloc_platform_query(void *context,
                                              nalloc_vm_info *info) {
  (void)context;
  const size_t page_size = nalloc_posix_page_size();
  if (page_size == 0U) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  size_t huge_page_size = 0U;
  uint32_t capabilities = 0U;
#if defined(__linux__)
  huge_page_size = nalloc_linux_thp_size();
  if (huge_page_size != 0U) {
    capabilities |= NALLOC_VM_CAP_HUGE_PAGE_QUERY;
#if defined(MADV_HUGEPAGE) && defined(MADV_NOHUGEPAGE)
    capabilities |= NALLOC_VM_CAP_HUGE_PAGE_ADVISE;
#endif
  }
  capabilities |= NALLOC_VM_CAP_LAZY_DISCARD;
#endif
  *info = (nalloc_vm_info){page_size, page_size, huge_page_size, capabilities};
  return NALLOC_VM_OK;
}

static nalloc_vm_status nalloc_platform_reserve(void *context, size_t bytes,
                                                size_t alignment,
                                                nalloc_vm_region *region) {
  (void)context;
  const size_t page_size = nalloc_posix_page_size();
  if (page_size == 0U) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  if (bytes % page_size != 0U || alignment < page_size) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  size_t total = 0U;
  if (!nalloc_size_add_checked(bytes, alignment, &total)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(MAP_NORESERVE)
  flags |= MAP_NORESERVE;
#endif
  void *raw = mmap(NULL, total, PROT_NONE, flags, -1, 0);
  if (raw == MAP_FAILED) {
    return nalloc_vm_status_from_errno(errno);
  }
  uintptr_t aligned = 0U;
  if (!nalloc_uintptr_align_up_checked((uintptr_t)raw, alignment, &aligned)) {
    (void)munmap(raw, total);
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const size_t prefix = (size_t)(aligned - (uintptr_t)raw);
  const size_t suffix = total - prefix - bytes;
  if (prefix != 0U && munmap(raw, prefix) != 0) {
    const int unmap_error = errno;
    (void)munmap(raw, total);
    return nalloc_vm_status_from_errno(unmap_error);
  }
  unsigned char *const aligned_pointer = (unsigned char *)aligned;
  if (suffix != 0U && munmap(aligned_pointer + bytes, suffix) != 0) {
    const int unmap_error = errno;
    (void)munmap(aligned_pointer, bytes + suffix);
    return nalloc_vm_status_from_errno(unmap_error);
  }
  *region = (nalloc_vm_region){aligned, bytes};
  return NALLOC_VM_OK;
}

static nalloc_vm_status nalloc_platform_commit(void *context, uintptr_t address,
                                               size_t bytes) {
  (void)context;
  return mprotect((void *)address, bytes, PROT_READ | PROT_WRITE) == 0
             ? NALLOC_VM_OK
             : nalloc_vm_status_from_errno(errno);
}

static nalloc_vm_status
nalloc_platform_decommit(void *context, uintptr_t address, size_t bytes) {
  (void)context;
  if (mprotect((void *)address, bytes, PROT_NONE) != 0) {
    return nalloc_vm_status_from_errno(errno);
  }
#if defined(__linux__) || defined(__APPLE__)
  if (madvise((void *)address, bytes, MADV_DONTNEED) == 0) {
    return NALLOC_VM_OK;
  }
  const int advice_error = errno;
  (void)mprotect((void *)address, bytes, PROT_READ | PROT_WRITE);
  return nalloc_vm_status_from_errno(advice_error);
#else
  (void)mprotect((void *)address, bytes, PROT_READ | PROT_WRITE);
  return NALLOC_VM_UNSUPPORTED;
#endif
}

static nalloc_vm_status
nalloc_platform_discard(void *context, uintptr_t address, size_t bytes) {
  (void)context;
#if defined(__linux__)
  return madvise((void *)address, bytes, MADV_FREE) == 0
             ? NALLOC_VM_OK
             : nalloc_vm_status_from_errno(errno);
#else
  (void)address;
  (void)bytes;
  return NALLOC_VM_UNSUPPORTED;
#endif
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status nalloc_platform_protect(void *context,
                                                uintptr_t address, size_t bytes,
                                                nalloc_vm_access access) {
  (void)context;
  int protection = PROT_NONE;
  if (access == NALLOC_VM_ACCESS_READ) {
    protection = PROT_READ;
  } else if (access == NALLOC_VM_ACCESS_READ_WRITE) {
    protection = PROT_READ | PROT_WRITE;
  }
  return mprotect((void *)address, bytes, protection) == 0
             ? NALLOC_VM_OK
             : nalloc_vm_status_from_errno(errno);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static nalloc_vm_status nalloc_platform_release(void *context,
                                                nalloc_vm_region region) {
  (void)context;
  return munmap((void *)region.base, region.bytes) == 0
             ? NALLOC_VM_OK
             : nalloc_vm_status_from_errno(errno);
}

/* Callback shape is fixed by nalloc_vm_huge_page_fn. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status
nalloc_platform_advise_huge(void *context, uintptr_t address, size_t bytes,
                            nalloc_vm_huge_page_mode mode) {
  (void)context;
#if defined(__linux__) && defined(MADV_HUGEPAGE) && defined(MADV_NOHUGEPAGE)
  const int advice =
      mode == NALLOC_VM_HUGE_PAGE_PREFER ? MADV_HUGEPAGE : MADV_NOHUGEPAGE;
  return madvise((void *)address, bytes, advice) == 0
             ? NALLOC_VM_OK
             : nalloc_vm_status_from_errno(errno);
#else
  (void)address;
  (void)bytes;
  (void)mode;
  return NALLOC_VM_UNSUPPORTED;
#endif
}
// NOLINTEND(bugprone-easily-swappable-parameters)

#else

static nalloc_vm_status nalloc_platform_query(void *context,
                                              nalloc_vm_info *info) {
  (void)context;
  (void)info;
  return NALLOC_VM_UNSUPPORTED;
}

static nalloc_vm_status nalloc_platform_reserve(void *context, size_t bytes,
                                                size_t alignment,
                                                nalloc_vm_region *region) {
  (void)context;
  (void)bytes;
  (void)alignment;
  (void)region;
  return NALLOC_VM_UNSUPPORTED;
}

static nalloc_vm_status nalloc_platform_range(void *context, uintptr_t address,
                                              size_t bytes) {
  (void)context;
  (void)address;
  (void)bytes;
  return NALLOC_VM_UNSUPPORTED;
}

static nalloc_vm_status nalloc_platform_protect(void *context,
                                                uintptr_t address, size_t bytes,
                                                nalloc_vm_access access) {
  (void)context;
  (void)address;
  (void)bytes;
  (void)access;
  return NALLOC_VM_UNSUPPORTED;
}

static nalloc_vm_status nalloc_platform_release(void *context,
                                                nalloc_vm_region region) {
  (void)context;
  (void)region;
  return NALLOC_VM_UNSUPPORTED;
}

/* Callback shape is fixed by nalloc_vm_huge_page_fn. */
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status
nalloc_platform_advise_huge(void *context, uintptr_t address, size_t bytes,
                            nalloc_vm_huge_page_mode mode) {
  (void)context;
  (void)address;
  (void)bytes;
  (void)mode;
  return NALLOC_VM_UNSUPPORTED;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

#define nalloc_platform_commit nalloc_platform_range
#define nalloc_platform_decommit nalloc_platform_range
#define nalloc_platform_discard nalloc_platform_range

#endif

// NOLINTEND(performance-no-int-to-ptr)

static const nalloc_vm_backend nalloc_platform_backend = {
    NULL,
    nalloc_platform_query,
    nalloc_platform_reserve,
    nalloc_platform_commit,
    nalloc_platform_decommit,
    nalloc_platform_discard,
    nalloc_platform_protect,
    nalloc_platform_release,
    nalloc_platform_advise_huge,
};

const nalloc_vm_backend *nalloc_vm_platform_backend(void) {
  return &nalloc_platform_backend;
}
