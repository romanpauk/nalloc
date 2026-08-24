#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>

#include <psapi.h>
#else
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif

#include "experiments/geometry/geometry_arithmetic.h"

enum {
  REGION_PAYLOAD,
  REGION_DESCRIPTOR,
  REGION_LOCAL,
  REGION_REMOTE,
  REGION_RUN,
  REGION_CHUNK,
  REGION_COUNT,
};

typedef struct {
  const char *name;
  uint64_t payload_bytes;
} geometry_profile;

typedef struct {
  void *base;
  size_t bytes;
} reserved_region;

typedef struct {
  uint64_t virtual_kib;
  uint64_t resident_kib;
  uint64_t committed_kib;
  uint64_t region_count;
} process_memory;

static const geometry_profile profiles[] = {
    {"g16", UINT64_C(16) << 40U},
    {"g4", UINT64_C(4) << 40U},
    {"g1", UINT64_C(1) << 40U},
};

static const char *const region_names[REGION_COUNT] = {
    "payload", "descriptor", "local", "remote", "run", "chunk",
};

static bool add_u64(uint64_t left, uint64_t right, uint64_t *result) {
  if (left > UINT64_MAX - right) {
    return false;
  }
  *result = left + right;
  return true;
}

static bool multiply_u64(uint64_t left, uint64_t right, uint64_t *result) {
  if (left != 0 && right > UINT64_MAX / left) {
    return false;
  }
  *result = left * right;
  return true;
}

static bool align_up_u64(uint64_t value, uint64_t alignment, uint64_t *result) {
  if (alignment == 0 || (alignment & (alignment - 1U)) != 0) {
    return false;
  }
  uint64_t with_slack = 0;
  if (!add_u64(value, alignment - 1U, &with_slack)) {
    return false;
  }
  *result = with_slack & ~(alignment - 1U);
  return true;
}

#if defined(_WIN32)
static uint64_t monotonic_nanoseconds(void) {
  LARGE_INTEGER counter;
  LARGE_INTEGER frequency;
  QueryPerformanceCounter(&counter);
  QueryPerformanceFrequency(&frequency);
  return (uint64_t)((long double)counter.QuadPart * 1000000000.0L /
                    (long double)frequency.QuadPart);
}

static uint64_t system_page_size(void) {
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  return (uint64_t)info.dwPageSize;
}

static bool reserve_aligned(size_t bytes, size_t alignment,
                            reserved_region *region) {
  if (bytes > SIZE_MAX - alignment) {
    return false;
  }
  const size_t total = bytes + alignment;
  for (unsigned int attempt = 0; attempt < 8U; ++attempt) {
    void *raw = VirtualAlloc(NULL, total, MEM_RESERVE, PAGE_NOACCESS);
    if (raw == NULL) {
      return false;
    }
    const uintptr_t raw_address = (uintptr_t)raw;
    const uintptr_t aligned =
        (raw_address + alignment - 1U) & ~(uintptr_t)(alignment - 1U);
    VirtualFree(raw, 0, MEM_RELEASE);
    void *exact =
        VirtualAlloc((void *)aligned, bytes, MEM_RESERVE, PAGE_NOACCESS);
    if (exact != NULL) {
      region->base = exact;
      region->bytes = bytes;
      return true;
    }
  }
  return false;
}

static void release_region(reserved_region *region) {
  if (region->base != NULL) {
    VirtualFree(region->base, 0, MEM_RELEASE);
    region->base = NULL;
  }
}

static process_memory read_process_memory(void) {
  PROCESS_MEMORY_COUNTERS_EX counters;
  memset(&counters, 0, sizeof(counters));
  counters.cb = sizeof(counters);
  process_memory result = {0};
  if (GetProcessMemoryInfo(GetCurrentProcess(),
                           (PROCESS_MEMORY_COUNTERS *)&counters,
                           sizeof(counters)) != 0) {
    result.resident_kib = (uint64_t)counters.WorkingSetSize >> 10U;
    result.committed_kib = (uint64_t)counters.PrivateUsage >> 10U;
  }
  return result;
}
#else
static uint64_t monotonic_nanoseconds(void) {
  struct timespec value;
  if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) {
    return 0;
  }
  return (uint64_t)value.tv_sec * UINT64_C(1000000000) +
         (uint64_t)value.tv_nsec;
}

static uint64_t system_page_size(void) {
  const long value = sysconf(_SC_PAGESIZE);
  return value > 0 ? (uint64_t)value : 0;
}

static bool reserve_aligned(size_t bytes, size_t alignment,
                            reserved_region *region) {
  if (bytes > SIZE_MAX - alignment) {
    return false;
  }
  const size_t total = bytes + alignment;
  int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(MAP_NORESERVE)
  flags |= MAP_NORESERVE;
#endif
  void *raw = mmap(NULL, total, PROT_NONE, flags, -1, 0);
  if (raw == MAP_FAILED) {
    return false;
  }

  const uintptr_t raw_address = (uintptr_t)raw;
  const uintptr_t aligned =
      (raw_address + alignment - 1U) & ~(uintptr_t)(alignment - 1U);
  const size_t prefix = (size_t)(aligned - raw_address);
  unsigned char *const aligned_pointer = (unsigned char *)raw + prefix;
  const size_t suffix = total - prefix - bytes;
  if (prefix != 0) {
    (void)munmap(raw, prefix);
  }
  if (suffix != 0) {
    (void)munmap(aligned_pointer + bytes, suffix);
  }
  region->base = aligned_pointer;
  region->bytes = bytes;
  return true;
}

static void release_region(reserved_region *region) {
  if (region->base != NULL) {
    (void)munmap(region->base, region->bytes);
    region->base = NULL;
  }
}

static bool parse_status_kib(const char *line, const char *label,
                             uint64_t *result) {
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
  const uintmax_t value = strtoumax(cursor, &end, 10);
  if (errno != 0 || end == cursor || value > UINT64_MAX) {
    return false;
  }
  while (*end == ' ' || *end == '\t') {
    ++end;
  }
  if (strncmp(end, "kB", 2U) != 0) {
    return false;
  }
  *result = (uint64_t)value;
  return true;
}

static process_memory read_process_memory(void) {
  process_memory result = {0};
  FILE *status = fopen("/proc/self/status", "r");
  if (status != NULL) {
    char line[256];
    while (fgets(line, sizeof(line), status) != NULL) {
      uint64_t value = 0;
      if (parse_status_kib(line, "VmSize:", &value)) {
        result.virtual_kib = value;
      } else if (parse_status_kib(line, "VmRSS:", &value)) {
        result.resident_kib = value;
      }
    }
    (void)fclose(status);
  }

  FILE *maps = fopen("/proc/self/maps", "r");
  if (maps != NULL) {
    char line[512];
    while (fgets(line, sizeof(line), maps) != NULL) {
      ++result.region_count;
    }
    (void)fclose(maps);
  }
  return result;
}
#endif

static int64_t signed_delta(uint64_t after, uint64_t before) {
  if (after >= before) {
    const uint64_t difference = after - before;
    return difference <= INT64_MAX ? (int64_t)difference : INT64_MAX;
  }
  const uint64_t difference = before - after;
  return difference <= INT64_MAX ? -(int64_t)difference : INT64_MIN;
}

static bool calculate_regions(const geometry_profile *profile,
                              uint64_t page_size,
                              uint64_t region_bytes[REGION_COUNT],
                              uint64_t *page_count, uint64_t *chunk_count) {
  if (page_size == 0 || profile->payload_bytes % page_size != 0) {
    return false;
  }
  *page_count = profile->payload_bytes / page_size;
  if (*page_count > (UINT64_C(1) << 32U)) {
    return false;
  }
  *chunk_count = (*page_count + NALLOC_GEOMETRY_CHUNK_PAGES - 1U) /
                 NALLOC_GEOMETRY_CHUNK_PAGES;
  region_bytes[REGION_PAYLOAD] = profile->payload_bytes;
  if (!multiply_u64(*page_count, NALLOC_GEOMETRY_DESCRIPTOR_BYTES,
                    &region_bytes[REGION_DESCRIPTOR]) ||
      !multiply_u64(*page_count, 64U, &region_bytes[REGION_LOCAL]) ||
      !multiply_u64(*page_count, 64U, &region_bytes[REGION_REMOTE]) ||
      !multiply_u64(*page_count, 32U, &region_bytes[REGION_RUN]) ||
      !multiply_u64(*chunk_count, 64U, &region_bytes[REGION_CHUNK])) {
    return false;
  }
  for (size_t index = 1; index < REGION_COUNT; ++index) {
    if (!align_up_u64(region_bytes[index], page_size, &region_bytes[index])) {
      return false;
    }
  }
  return true;
}

static const geometry_profile *find_profile(const char *name) {
  for (size_t index = 0; index < sizeof(profiles) / sizeof(profiles[0]);
       ++index) {
    if (strcmp(name, profiles[index].name) == 0) {
      return &profiles[index];
    }
  }
  return NULL;
}

static int run_profile(const geometry_profile *profile) {
  const uint64_t page_size = system_page_size();
  uint64_t region_bytes[REGION_COUNT] = {0};
  uint64_t page_count = 0;
  uint64_t chunk_count = 0;
  if (!calculate_regions(profile, page_size, region_bytes, &page_count,
                         &chunk_count)) {
    fprintf(stderr, "geometry calculation failed\n");
    return 2;
  }
  if (sizeof(size_t) < sizeof(uint64_t)) {
    fprintf(stderr, "geometry probe requires a 64-bit size_t\n");
    return 2;
  }

  uint64_t chunk_alignment = 0;
  if (!multiply_u64(page_size, NALLOC_GEOMETRY_CHUNK_PAGES, &chunk_alignment)) {
    return 2;
  }
  reserved_region regions[REGION_COUNT] = {0};
  const process_memory before = read_process_memory();
  const uint64_t reserve_start = monotonic_nanoseconds();
  size_t reserved_count = 0;
  for (; reserved_count < REGION_COUNT; ++reserved_count) {
    const uint64_t alignment =
        reserved_count == REGION_PAYLOAD ? chunk_alignment : page_size;
    if (region_bytes[reserved_count] > SIZE_MAX || alignment > SIZE_MAX ||
        !reserve_aligned((size_t)region_bytes[reserved_count],
                         (size_t)alignment, &regions[reserved_count])) {
      break;
    }
  }
  const uint64_t reserve_end = monotonic_nanoseconds();
  const process_memory reserved = read_process_memory();

  printf("profile=%s\n", profile->name);
  printf("page_size=%" PRIu64 "\n", page_size);
  printf("page_count=%" PRIu64 "\n", page_count);
  printf("chunk_count=%" PRIu64 "\n", chunk_count);
  for (size_t index = 0; index < REGION_COUNT; ++index) {
    printf("%s_bytes=%" PRIu64 "\n", region_names[index], region_bytes[index]);
    if (regions[index].base != NULL) {
      printf("%s_base=%p\n", region_names[index], regions[index].base);
    }
  }
  printf("reserve_ns=%" PRIu64 "\n", reserve_end - reserve_start);
  printf("virtual_before_kib=%" PRIu64 "\n", before.virtual_kib);
  printf("virtual_reserved_kib=%" PRIu64 "\n", reserved.virtual_kib);
  printf("virtual_delta_kib=%" PRId64 "\n",
         signed_delta(reserved.virtual_kib, before.virtual_kib));
  printf("resident_before_kib=%" PRIu64 "\n", before.resident_kib);
  printf("resident_reserved_kib=%" PRIu64 "\n", reserved.resident_kib);
  printf("resident_delta_kib=%" PRId64 "\n",
         signed_delta(reserved.resident_kib, before.resident_kib));
  printf("committed_delta_kib=%" PRId64 "\n",
         signed_delta(reserved.committed_kib, before.committed_kib));
  printf("region_delta=%" PRId64 "\n",
         signed_delta(reserved.region_count, before.region_count));

  const bool payload_is_aligned = regions[REGION_PAYLOAD].base != NULL &&
                                  (((uintptr_t)regions[REGION_PAYLOAD].base &
                                    (uintptr_t)(chunk_alignment - 1U)) == 0);
  const uint64_t release_start = monotonic_nanoseconds();
  for (size_t index = reserved_count; index > 0; --index) {
    release_region(&regions[index - 1U]);
  }
  const uint64_t release_end = monotonic_nanoseconds();
  const process_memory released = read_process_memory();
  printf("release_ns=%" PRIu64 "\n", release_end - release_start);
  printf("virtual_after_release_kib=%" PRIu64 "\n", released.virtual_kib);
  printf("resident_after_release_kib=%" PRIu64 "\n", released.resident_kib);

  if (reserved_count != REGION_COUNT) {
    printf("result=reservation_failed\n");
    return 1;
  }
  if (!payload_is_aligned) {
    printf("result=payload_alignment_failed\n");
    return 1;
  }
  printf("result=success\n");
  return 0;
}

int main(int argc, char **argv) {
  const char *profile_name = "g16";
  if (argc == 2 && strncmp(argv[1], "--profile=", 10) == 0) {
    profile_name = argv[1] + 10;
  } else if (argc != 1) {
    fprintf(stderr, "usage: %s [--profile=g16|g4|g1]\n", argv[0]);
    return 2;
  }
  const geometry_profile *profile = find_profile(profile_name);
  if (profile == NULL) {
    fprintf(stderr, "unknown geometry profile: %s\n", profile_name);
    return 2;
  }
  return run_profile(profile);
}
