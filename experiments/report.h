#ifndef NALLOC_PROBE_REPORT_H
#define NALLOC_PROBE_REPORT_H
#include "index.h"
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>

static void require(bool ok) {
  if (!ok) {
    fputs("allocator probe failed\n", stderr);
    exit(EXIT_FAILURE);
  }
}

static long faults(void) {
  struct rusage usage;
  require(getrusage(RUSAGE_SELF, &usage) == 0);
  return usage.ru_minflt;
}

static unsigned resident(void *data, size_t bytes, size_t page) {
  unsigned char vector[4096];
  require(bytes / page <= sizeof(vector));
  require(mincore(data, bytes, vector) == 0);
  unsigned count = 0;
  for (size_t i = 0; i < bytes / page; ++i) {
    count += vector[i] & 1U;
  }
  return count;
}

static void report(const char *stage, long before, const na_pool *pool,
                   na_root *root, unsigned extra_metadata) {
  long delta = faults() - before;
  FILE *maps = fopen("/proc/self/smaps", "r");
  require(maps != NULL);
  char line[512];
  unsigned long begin = 0, end = 0;
  size_t rss = 0, huge = 0, value = 0;
  bool payload = false;
  while (fgets(line, sizeof(line), maps) != NULL) {
    if (sscanf(line, "%lx-%lx", &begin, &end) == 2) {
      payload = begin >= (uintptr_t)root->data &&
                end <= (uintptr_t)root->data + root->capacity * root->page;
    } else if (payload && sscanf(line, "Rss: %zu kB", &value) == 1) {
      rss += value;
    } else if (payload && sscanf(line, "AnonHugePages: %zu kB", &value) == 1) {
      huge += value;
    }
  }
  require(fclose(maps) == 0);
  size_t meta_bytes = na_round((size_t)(root->slots - (unsigned char *)root) +
                                   root->capacity * na_slot_size(root->page),
                               root->page);
  unsigned metadata =
      extra_metadata + resident(root, meta_bytes, root->page) +
      resident(atomic_load(&pool->index),
               na_round(sizeof(na_index), pool->page), pool->page);
  printf("%s,%ld,%u,%u,%zu,%zu,%zu\n", stage, delta,
         resident(root->data, root->capacity * root->page, root->page),
         metadata, rss, huge, atomic_load(&pool->retained));
}

#endif
