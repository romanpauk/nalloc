//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#define _GNU_SOURCE
#include "binding.h"
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

enum { BATCH = 8192, SMALL = 2048, BYTES = BATCH * SMALL, SPARSE = 65536 };
static void *pointers[SPARSE];

static void require(bool ok) {
  if (!ok) {
    fputs("malloc probe failed\n", stderr);
    exit(EXIT_FAILURE);
  }
}

static long faults(void) {
  struct rusage usage;
  require(getrusage(RUSAGE_SELF, &usage) == 0);
  return usage.ru_minflt;
}

static void report(const char *stage, size_t live, long before) {
  struct rusage usage;
  require(getrusage(RUSAGE_SELF, &usage) == 0);
  size_t rss = 0, huge = 0;
#ifdef __linux__
  char text[4096];
  int file = open("/proc/self/smaps_rollup", O_RDONLY);
  require(file >= 0);
  ssize_t length = read(file, text, sizeof(text) - 1);
  require(length > 0 && (size_t)length < sizeof(text) - 1);
  text[length] = '\0';
  require(close(file) == 0);
  char *field = strstr(text, "\nRss:");
  require(field != NULL && sscanf(field, "\nRss: %zu", &rss) == 1);
  field = strstr(text, "\nAnonHugePages:");
  require(field != NULL && sscanf(field, "\nAnonHugePages: %zu", &huge) == 1);
#else /* no huge-page count */
  rss = (size_t)resident_pages() * (size_t)getpagesize() / 1024;
#endif
  printf("%s,%zu,%ld,%ld,%zu,%ld,%zu\n", stage, live, usage.ru_minflt - before,
         usage.ru_majflt, rss, usage.ru_maxrss, huge);
}

static void touch(void *pointer, size_t bytes, size_t page) {
  volatile unsigned char *data = pointer;
  for (size_t offset = 0; offset < bytes; offset += page) {
    data[offset] = 73;
  }
  data[bytes - 1] = 73;
}

static void dense(size_t page) {
  for (int repeat = 0; repeat < 2; ++repeat) {
    long before = faults();
    for (size_t i = 0; i < BATCH; ++i) {
      pointers[i] = malloc(SMALL);
      require(pointers[i] != NULL);
    }
    report("small_untouched", BYTES, before);
    before = faults();
    for (size_t i = 0; i < BATCH; ++i) {
      touch(pointers[i], SMALL, page);
    }
    report("small_touched", BYTES, before);
    before = faults();
    for (size_t i = 0; i < BATCH; ++i) {
      free(pointers[i]);
    }
    report("small_freed", 0, before);
    before = faults();
    void *large = malloc(BYTES);
    require(large != NULL);
    report("large_untouched", BYTES, before);
    before = faults();
    touch(large, BYTES, page);
    report("large_touched", BYTES, before);
    before = faults();
    free(large);
    report("large_freed", 0, before);
  }
}

static void sparse(size_t page) {
  enum { KEEP = 256, SOURCE = 80, TARGET = 256 };
  void *survivors[SPARSE / KEEP] = {0};
  for (unsigned repeat = 0; repeat < 2; ++repeat) {
    long before = faults();
    for (size_t i = 0; i < SPARSE; ++i) {
      pointers[i] = malloc(SOURCE);
      require(pointers[i] != NULL);
    }
    report("source_untouched", SPARSE * SOURCE, before);
    before = faults();
    for (size_t i = 0; i < SPARSE; ++i) {
      touch(pointers[i], SOURCE, page);
    }
    report("source_touched", SPARSE * SOURCE, before);
    before = faults();
    for (size_t i = 0; i < SPARSE; ++i) {
      if (i % KEEP == 0) {
        survivors[i / KEEP] = pointers[i];
      } else {
        free(pointers[i]);
      }
    }
    size_t live = SPARSE / KEEP * SOURCE;
    report("survivors", live, before);
    before = faults();
    for (size_t i = 0; i < SPARSE; ++i) {
      pointers[i] = malloc(TARGET);
      require(pointers[i] != NULL);
    }
    report("target_untouched", live + SPARSE * TARGET, before);
    before = faults();
    for (size_t i = 0; i < SPARSE; ++i) {
      touch(pointers[i], TARGET, page);
    }
    report("target_touched", live + SPARSE * TARGET, before);
    before = faults();
    for (size_t i = 0; i < SPARSE; ++i) {
      free(pointers[i]);
    }
    report("target_freed", live, before);
    before = faults();
    for (size_t i = 0; i < SPARSE / KEEP; ++i) {
      volatile unsigned char *data = survivors[i];
      require(data[0] == 73 && data[SOURCE - 1] == 73);
      free(survivors[i]);
    }
    report("source_freed", 0, before);
  }
}

int main(int argc, char **argv) {
  require(argc == 1 || (argc == 2 && strcmp(argv[1], "--sparse") == 0));
  if (allocation_provider() == NULL) {
    return EXIT_FAILURE;
  }
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  require(page != 0 && page <= 65536);
  require(setvbuf(stdout, NULL, _IONBF, 0) == 0);
  memset(pointers, 0, (argc == 1 ? BATCH : SPARSE) * sizeof(pointers[0]));
  puts("stage,live_requested_bytes,minor_faults,major_faults_total,rss_kib,"
       "peak_rss_kib,anon_huge_kib");
  report("baseline", 0, faults());
  if (argc == 1) {
    dense(page);
  } else {
    sparse(page);
  }
}
