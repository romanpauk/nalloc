#include "experiments/vm/discard_model.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#if !defined(ENOTSUP)
#define ENOTSUP EINVAL
#endif

#if defined(_WIN32)
#include <windows.h>

#include <psapi.h>
#elif defined(__linux__)
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#define NALLOC_MINCORE_BATCH_PAGES ((size_t)UINT32_C(256))

static bool add_size(size_t left, size_t right, size_t *result) {
  if (result == NULL || left > SIZE_MAX - right) {
    return false;
  }
  *result = left + right;
  return true;
}

static bool align_up_uintptr(uintptr_t value, size_t alignment,
                             uintptr_t *result) {
  if (result == NULL || alignment == 0U ||
      (alignment & (alignment - 1U)) != 0U ||
      value > UINTPTR_MAX - (alignment - 1U)) {
    return false;
  }
  *result = (value + alignment - 1U) & ~(uintptr_t)(alignment - 1U);
  return true;
}

const char *nalloc_discard_mode_name(nalloc_discard_mode mode) {
  switch (mode) {
  case NALLOC_DISCARD_RETAIN:
    return "retain";
  case NALLOC_DISCARD_LAZY:
    return "lazy";
  case NALLOC_DISCARD_EAGER:
    return "eager";
  default:
    return "invalid";
  }
}

const char *nalloc_thp_mode_name(nalloc_thp_mode mode) {
  switch (mode) {
  case NALLOC_THP_DEFAULT:
    return "default";
  case NALLOC_THP_DISABLE:
    return "nohuge";
  case NALLOC_THP_ENABLE:
    return "huge";
  default:
    return "invalid";
  }
}

const char *nalloc_discard_reclaim_mode_name(nalloc_discard_reclaim_mode mode) {
  switch (mode) {
  case NALLOC_DISCARD_RECLAIM_NONE:
    return "none";
  case NALLOC_DISCARD_RECLAIM_PAGEOUT:
    return "pageout";
  default:
    return "invalid";
  }
}

size_t nalloc_system_page_size(void) {
#if defined(_WIN32)
  SYSTEM_INFO information;
  GetSystemInfo(&information);
  return (size_t)information.dwPageSize;
#elif defined(__linux__)
  const long result = sysconf(_SC_PAGESIZE);
  return result > 0 ? (size_t)result : 0U;
#else
  return 0U;
#endif
}

bool nalloc_discard_region_create(size_t bytes, nalloc_discard_region *region) {
  if (region == NULL) {
    return false;
  }
  *region = (nalloc_discard_region){0};
  const size_t page_size = nalloc_system_page_size();
  if (page_size == 0U || bytes == 0U || bytes % page_size != 0U) {
    return false;
  }

  size_t guarded_bytes = 0U;
  size_t total_bytes = 0U;
  if (!add_size(bytes, page_size, &guarded_bytes) ||
      !add_size(guarded_bytes, page_size, &guarded_bytes) ||
      !add_size(guarded_bytes, NALLOC_DISCARD_HUGE_ALIGNMENT, &total_bytes)) {
    return false;
  }

#if defined(_WIN32)
  unsigned char *raw = (unsigned char *)VirtualAlloc(
      NULL, total_bytes, MEM_RESERVE, PAGE_NOACCESS);
  if (raw == NULL) {
    return false;
  }
  uintptr_t aligned = 0U;
  if (!align_up_uintptr((uintptr_t)raw + page_size,
                        NALLOC_DISCARD_HUGE_ALIGNMENT, &aligned)) {
    (void)VirtualFree(raw, 0U, MEM_RELEASE);
    return false;
  }
  void *const aligned_pointer = raw + (aligned - (uintptr_t)raw);
  void *base = VirtualAlloc(aligned_pointer, bytes, MEM_COMMIT, PAGE_READWRITE);
  if (base == NULL) {
    (void)VirtualFree(raw, 0U, MEM_RELEASE);
    return false;
  }
  region->base = base;
  region->bytes = bytes;
  region->page_size = page_size;
  region->mapping_base = raw;
  region->mapping_bytes = total_bytes;
  return true;
#elif defined(__linux__)
  unsigned char *raw = (unsigned char *)mmap(
      NULL, total_bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (raw == MAP_FAILED) {
    return false;
  }
  uintptr_t aligned = 0U;
  if (!align_up_uintptr((uintptr_t)raw + page_size,
                        NALLOC_DISCARD_HUGE_ALIGNMENT, &aligned)) {
    (void)munmap(raw, total_bytes);
    return false;
  }
  unsigned char *const base = raw + (aligned - (uintptr_t)raw);
  unsigned char *const mapping_base = base - page_size;
  unsigned char *const mapping_end = base + bytes + page_size;
  const size_t prefix = (size_t)(mapping_base - raw);
  const size_t suffix = total_bytes - (size_t)(mapping_end - raw);
  if (prefix != 0U) {
    (void)munmap(raw, prefix);
  }
  if (suffix != 0U) {
    (void)munmap(mapping_end, suffix);
  }
  if (mprotect(base, bytes, PROT_READ | PROT_WRITE) != 0) {
    (void)munmap(mapping_base, guarded_bytes);
    return false;
  }
  region->base = base;
  region->bytes = bytes;
  region->page_size = page_size;
  region->mapping_base = mapping_base;
  region->mapping_bytes = guarded_bytes;
  return true;
#else
  (void)guarded_bytes;
  (void)total_bytes;
  return false;
#endif
}

void nalloc_discard_region_destroy(nalloc_discard_region *region) {
  if (region == NULL || region->mapping_base == NULL) {
    return;
  }
#if defined(_WIN32)
  (void)VirtualFree(region->mapping_base, 0U, MEM_RELEASE);
#elif defined(__linux__)
  (void)munmap(region->mapping_base, region->mapping_bytes);
#endif
  *region = (nalloc_discard_region){0};
}

static bool prepare_reuse(nalloc_discard_region *region) {
  if (!region->needs_commit) {
    return true;
  }
#if defined(_WIN32)
  void *result =
      VirtualAlloc(region->base, region->bytes, MEM_COMMIT, PAGE_READWRITE);
  if (result == NULL) {
    return false;
  }
  region->needs_commit = false;
  return true;
#else
  return false;
#endif
}

bool nalloc_discard_region_fill(nalloc_discard_region *region, uint8_t value) {
  if (region == NULL || region->base == NULL || region->page_size == 0U ||
      !prepare_reuse(region)) {
    return false;
  }
  volatile uint8_t *const bytes = (volatile uint8_t *)region->base;
  for (size_t offset = 0U; offset < region->bytes;
       offset += region->page_size) {
    bytes[offset] = value;
  }
  return true;
}

bool nalloc_discard_region_apply(nalloc_discard_region *region,
                                 nalloc_discard_mode mode, int *error_code) {
  if (error_code != NULL) {
    *error_code = 0;
  }
  if (region == NULL || region->base == NULL || region->needs_commit ||
      (mode != NALLOC_DISCARD_RETAIN && mode != NALLOC_DISCARD_LAZY &&
       mode != NALLOC_DISCARD_EAGER)) {
    if (error_code != NULL) {
      *error_code = EINVAL;
    }
    return false;
  }
  if (mode == NALLOC_DISCARD_RETAIN) {
    return true;
  }

#if defined(_WIN32)
  if (mode == NALLOC_DISCARD_LAZY) {
    if (VirtualAlloc(region->base, region->bytes, MEM_RESET, PAGE_READWRITE) !=
        NULL) {
      return true;
    }
  } else if (VirtualFree(region->base, region->bytes, MEM_DECOMMIT) != 0) {
    region->needs_commit = true;
    return true;
  }
  if (error_code != NULL) {
    *error_code = (int)GetLastError();
  }
  return false;
#elif defined(__linux__)
  int advice = MADV_DONTNEED;
  if (mode == NALLOC_DISCARD_LAZY) {
#if defined(MADV_FREE)
    advice = MADV_FREE;
#else
    if (error_code != NULL) {
      *error_code = ENOTSUP;
    }
    return false;
#endif
  }
  if (madvise(region->base, region->bytes, advice) == 0) {
    return true;
  }
  if (error_code != NULL) {
    *error_code = errno;
  }
  return false;
#else
  if (error_code != NULL) {
    *error_code = ENOTSUP;
  }
  return false;
#endif
}

bool nalloc_discard_region_reclaim(nalloc_discard_region *region,
                                   nalloc_discard_reclaim_mode mode,
                                   int *error_code) {
  if (error_code != NULL) {
    *error_code = 0;
  }
  if (region == NULL || region->base == NULL ||
      (mode != NALLOC_DISCARD_RECLAIM_NONE &&
       mode != NALLOC_DISCARD_RECLAIM_PAGEOUT)) {
    if (error_code != NULL) {
      *error_code = EINVAL;
    }
    return false;
  }
  if (mode == NALLOC_DISCARD_RECLAIM_NONE) {
    return true;
  }

#if defined(__linux__) && defined(MADV_PAGEOUT)
  if (region->needs_commit) {
    if (error_code != NULL) {
      *error_code = EINVAL;
    }
    return false;
  }
  if (madvise(region->base, region->bytes, MADV_PAGEOUT) == 0) {
    return true;
  }
  if (error_code != NULL) {
    *error_code = errno;
  }
  return false;
#else
  if (error_code != NULL) {
    *error_code = ENOTSUP;
  }
  return false;
#endif
}

bool nalloc_discard_region_retouch(nalloc_discard_region *region,
                                   nalloc_retouch_pattern pattern,
                                   nalloc_content_observation *observation) {
  if (region == NULL || region->base == NULL || observation == NULL ||
      region->page_size == 0U || !prepare_reuse(region)) {
    return false;
  }
  *observation = (nalloc_content_observation){0};
  volatile uint8_t *const bytes = (volatile uint8_t *)region->base;
  for (size_t offset = 0U; offset < region->bytes;
       offset += region->page_size) {
    const uint8_t value = bytes[offset];
    if (value == pattern.expected) {
      ++observation->preserved_pages;
    } else if (value == 0U) {
      ++observation->zero_pages;
    } else {
      ++observation->other_pages;
    }
    bytes[offset] = pattern.replacement;
    ++observation->page_count;
  }
  return true;
}

bool nalloc_discard_region_write_pages(nalloc_discard_region *region,
                                       uint8_t value, size_t *page_count) {
  if (region == NULL || region->base == NULL || page_count == NULL ||
      region->page_size == 0U || !prepare_reuse(region)) {
    return false;
  }
  *page_count = 0U;
  volatile uint8_t *const bytes = (volatile uint8_t *)region->base;
  for (size_t offset = 0U; offset < region->bytes;
       offset += region->page_size) {
    bytes[offset] = value;
    ++*page_count;
  }
  return true;
}

bool nalloc_discard_region_advise_thp(nalloc_discard_region *region,
                                      nalloc_thp_mode mode, int *error_code) {
  if (error_code != NULL) {
    *error_code = 0;
  }
  if (region == NULL || region->base == NULL ||
      (mode != NALLOC_THP_DEFAULT && mode != NALLOC_THP_DISABLE &&
       mode != NALLOC_THP_ENABLE)) {
    if (error_code != NULL) {
      *error_code = EINVAL;
    }
    return false;
  }
  if (mode == NALLOC_THP_DEFAULT) {
    return true;
  }
#if defined(__linux__) && defined(MADV_HUGEPAGE) && defined(MADV_NOHUGEPAGE)
  const int advice =
      mode == NALLOC_THP_ENABLE ? MADV_HUGEPAGE : MADV_NOHUGEPAGE;
  if (madvise(region->base, region->bytes, advice) == 0) {
    return true;
  }
  if (error_code != NULL) {
    *error_code = errno;
  }
  return false;
#else
  if (error_code != NULL) {
    *error_code = ENOTSUP;
  }
  return false;
#endif
}

#if defined(__linux__)
static bool observe_residency(const nalloc_discard_region *region,
                              size_t *resident_pages) {
  unsigned char vector[NALLOC_MINCORE_BATCH_PAGES];
  *resident_pages = 0U;
  unsigned char *cursor = (unsigned char *)region->base;
  size_t remaining_pages = region->bytes / region->page_size;
  while (remaining_pages != 0U) {
    const size_t batch_pages = remaining_pages < NALLOC_MINCORE_BATCH_PAGES
                                   ? remaining_pages
                                   : NALLOC_MINCORE_BATCH_PAGES;
    const size_t batch_bytes = batch_pages * region->page_size;
    if (mincore(cursor, batch_bytes, vector) != 0) {
      return false;
    }
    for (size_t index = 0U; index < batch_pages; ++index) {
      *resident_pages += (vector[index] & 1U) != 0U ? 1U : 0U;
    }
    cursor += batch_bytes;
    remaining_pages -= batch_pages;
  }
  return true;
}

static bool parse_smaps_kib(const char *line, const char *label,
                            uint64_t *bytes) {
  const size_t label_length = strlen(label);
  if (strncmp(line, label, label_length) != 0) {
    return false;
  }
  const char *cursor = line + label_length;
  while (*cursor == ' ' || *cursor == '\t') {
    ++cursor;
  }
  errno = 0;
  char *end = NULL;
  const uintmax_t kib = strtoumax(cursor, &end, 10);
  if (errno != 0 || end == cursor || kib > UINT64_MAX / UINT64_C(1024)) {
    return false;
  }
  while (*end == ' ' || *end == '\t') {
    ++end;
  }
  if (strncmp(end, "kB", 2U) != 0) {
    return false;
  }
  *bytes = (uint64_t)kib * UINT64_C(1024);
  return true;
}

static bool parse_smaps_header(const char *line, uintmax_t *begin,
                               uintmax_t *end) {
  errno = 0;
  char *separator = NULL;
  const uintmax_t parsed_begin = strtoumax(line, &separator, 16);
  if (errno != 0 || separator == line || *separator != '-') {
    return false;
  }
  char *suffix = NULL;
  const uintmax_t parsed_end = strtoumax(separator + 1, &suffix, 16);
  if (errno != 0 || suffix == separator + 1 ||
      (*suffix != ' ' && *suffix != '\t') || parsed_end <= parsed_begin) {
    return false;
  }
  *begin = parsed_begin;
  *end = parsed_end;
  return true;
}

static void observe_smaps(const nalloc_discard_region *region,
                          nalloc_mapping_observation *observation) {
  FILE *smaps = fopen("/proc/self/smaps", "r");
  if (smaps == NULL) {
    return;
  }
  const uintptr_t target_begin = (uintptr_t)region->base;
  const uintptr_t target_end = target_begin + region->bytes;
  bool overlaps = false;
  bool found = false;
  char line[512];
  while (fgets(line, sizeof(line), smaps) != NULL) {
    uintmax_t begin = 0U;
    uintmax_t end = 0U;
    if (parse_smaps_header(line, &begin, &end)) {
      overlaps = begin < target_end && end > target_begin;
      found = found || overlaps;
      continue;
    }
    if (!overlaps) {
      continue;
    }
    uint64_t value = 0U;
    if (parse_smaps_kib(line, "Rss:", &value)) {
      observation->rss_bytes += value;
    } else if (parse_smaps_kib(line, "AnonHugePages:", &value)) {
      observation->anonymous_huge_bytes += value;
    }
  }
  (void)fclose(smaps);
  observation->rss_available = found;
}
#endif

bool nalloc_discard_region_observe(const nalloc_discard_region *region,
                                   nalloc_mapping_observation *observation) {
  if (region == NULL || region->base == NULL || observation == NULL ||
      region->page_size == 0U) {
    return false;
  }
  *observation = (nalloc_mapping_observation){0};
  observation->page_count = region->bytes / region->page_size;
#if defined(__linux__)
  if (!observe_residency(region, &observation->resident_pages)) {
    return false;
  }
  observe_smaps(region, observation);
  return true;
#elif defined(_WIN32)
  PSAPI_WORKING_SET_EX_INFORMATION entries[NALLOC_MINCORE_BATCH_PAGES];
  size_t remaining_pages = observation->page_count;
  unsigned char *cursor = (unsigned char *)region->base;
  while (remaining_pages != 0U) {
    const size_t batch_pages = remaining_pages < NALLOC_MINCORE_BATCH_PAGES
                                   ? remaining_pages
                                   : NALLOC_MINCORE_BATCH_PAGES;
    memset(entries, 0, batch_pages * sizeof(entries[0]));
    for (size_t index = 0U; index < batch_pages; ++index) {
      entries[index].VirtualAddress = cursor + index * region->page_size;
    }
    if (QueryWorkingSetEx(GetCurrentProcess(), entries,
                          (DWORD)(batch_pages * sizeof(entries[0]))) == 0) {
      return false;
    }
    for (size_t index = 0U; index < batch_pages; ++index) {
      observation->resident_pages +=
          entries[index].VirtualAttributes.Valid != 0U ? 1U : 0U;
    }
    cursor += batch_pages * region->page_size;
    remaining_pages -= batch_pages;
  }
  return true;
#else
  return false;
#endif
}

bool nalloc_fault_count_read(nalloc_fault_count *count) {
  if (count == NULL) {
    return false;
  }
  *count = (nalloc_fault_count){0};
#if defined(__linux__)
  struct rusage usage;
  if (getrusage(RUSAGE_SELF, &usage) != 0 || usage.ru_minflt < 0 ||
      usage.ru_majflt < 0) {
    return false;
  }
  count->minor = (uint64_t)usage.ru_minflt;
  count->major = (uint64_t)usage.ru_majflt;
  count->separate = true;
  return true;
#elif defined(_WIN32)
  PROCESS_MEMORY_COUNTERS counters;
  memset(&counters, 0, sizeof(counters));
  counters.cb = sizeof(counters);
  if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) ==
      0) {
    return false;
  }
  count->minor = counters.PageFaultCount;
  count->separate = false;
  return true;
#else
  return false;
#endif
}

bool nalloc_fault_count_delta(nalloc_fault_count after,
                              nalloc_fault_count before,
                              nalloc_fault_count *delta) {
  if (delta == NULL || after.minor < before.minor ||
      after.major < before.major || after.separate != before.separate) {
    return false;
  }
  delta->minor = after.minor - before.minor;
  delta->major = after.major - before.major;
  delta->separate = after.separate;
  return true;
}
