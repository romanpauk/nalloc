#define _GNU_SOURCE
#include "range.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

enum { PAGES = 256, STRIDE = 64 };

static void require(int ok, const char *operation) {
  if (!ok) {
    fprintf(stderr, "reuse probe failed: %s\n", operation);
    exit(EXIT_FAILURE);
  }
}

static size_t round_pages(size_t bytes, size_t page) {
  return (bytes + page - 1U) / page * page;
}

static unsigned char *map_guarded(size_t bytes, size_t page) {
  void *mapping = mmap(NULL, bytes + 2U * page, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  require(mapping != MAP_FAILED, "mmap");
  unsigned char *body = (unsigned char *)mapping + page;
  require(mprotect(body, bytes, PROT_READ | PROT_WRITE) == 0, "mprotect");
  require(madvise(body, bytes, MADV_NOHUGEPAGE) == 0, "MADV_NOHUGEPAGE");
  return body;
}

static long faults(void) {
  struct rusage usage;
  require(getrusage(RUSAGE_SELF, &usage) == 0, "getrusage");
  return usage.ru_minflt;
}

static unsigned resident(void *data, size_t bytes) {
  unsigned char pages[PAGES];
  require(mincore(data, bytes, pages) == 0, "mincore");
  unsigned count = 0;
  for (unsigned i = 0; i < PAGES; ++i) {
    count += pages[i] & 1U;
  }
  return count;
}

static void variable(na_span *span, uint64_t *used, unsigned char *data,
                     size_t page) {
  span->capacity = PAGES;
  for (uint32_t i = 0; i < PAGES; i += 4) {
    require(na_take(span, used, 4, 1, 0) == i, "variable allocation");
    for (uint32_t j = i; j < i + 4; ++j) {
      data[(size_t)j * page] = 1;
    }
  }
  for (uint32_t i = 0; i < PAGES; i += 4) {
    na_give(span, used, i);
  }
}

static void fixed(na_span *span, uint64_t *used, unsigned char *data,
                  size_t bytes, int touch) {
  span->capacity = (uint32_t)(bytes / STRIDE);
  uint32_t *length = span->length;
  span->length = NULL;
  for (uint32_t i = 0; i < span->capacity; ++i) {
    require(na_take(span, used, 1, 1, 0) == i, "fixed allocation");
    if (touch) {
      data[(size_t)i * STRIDE] = 2;
    }
  }
  for (uint32_t i = 0; i < span->capacity; ++i) {
    na_give(span, used, i);
  }
  span->length = length;
}

int main(void) {
  long native_page = sysconf(_SC_PAGESIZE);
  require(native_page > 0 && native_page <= 65536 && native_page % STRIDE == 0,
          "supported native page size");
  size_t page = (size_t)native_page;
  size_t bytes = PAGES * page;
  size_t words = bytes / STRIDE / 64U;
  size_t meta_bytes = round_pages(
      2U * words * sizeof(uint64_t) + PAGES * sizeof(uint32_t), page);
  unsigned char *data = map_guarded(bytes, page);
  unsigned char *meta = map_guarded(meta_bytes, page);
  uint64_t *used = (uint64_t *)meta;
  _Atomic uint64_t *returned = (_Atomic uint64_t *)(used + words);
  uint32_t *length = (uint32_t *)(returned + words);
  for (size_t i = 0; i < words; ++i) {
    atomic_init(&returned[i], 0);
  }
  require(atomic_is_lock_free(returned), "lock-free 64-bit atomics");
  na_span span = {returned, length, PAGES, 0, 0};
  printf("page_bytes=%zu payload_bytes=%zu metadata_mapping_bytes=%zu\n", page,
         bytes, meta_bytes);
  puts("stage,minor_faults,payload_resident_pages");
  (void)faults();
  require(resident(data, bytes) == 0, "fresh payload is not resident");

  long before = faults();
  fixed(&span, used, data, bytes, 0);
  long delta = faults() - before;
  require(resident(data, bytes) == 0, "bookkeeping never touches payload");
  printf("untouched_fixed,%ld,%u\n", delta, resident(data, bytes));

  before = faults();
  variable(&span, used, data, page);
  delta = faults() - before;
  printf("variable_touch,%ld,%u\n", delta, resident(data, bytes));

  before = faults();
  fixed(&span, used, data, bytes, 1);
  delta = faults() - before;
  printf("fixed_reuse,%ld,%u\n", delta, resident(data, bytes));

  require(madvise(data, bytes, MADV_DONTNEED) == 0, "MADV_DONTNEED");
  require(resident(data, bytes) == 0, "discard releases payload residency");
  before = faults();
  variable(&span, used, data, page);
  delta = faults() - before;
  printf("variable_after_discard,%ld,%u\n", delta, resident(data, bytes));

  require(munmap(meta - page, meta_bytes + 2U * page) == 0, "unmap metadata");
  require(munmap(data - page, bytes + 2U * page) == 0, "unmap payload");
  return 0;
}
