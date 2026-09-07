#define _GNU_SOURCE
#include "binding.h"
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

enum { BATCH = 8192, SMALL = 2048, BYTES = BATCH * SMALL };
static void *pointers[BATCH];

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
  char text[4096];
  int file = open("/proc/self/smaps_rollup", O_RDONLY);
  require(file >= 0);
  ssize_t length = read(file, text, sizeof(text) - 1);
  require(length > 0 && (size_t)length < sizeof(text) - 1);
  text[length] = '\0';
  require(close(file) == 0);
  size_t rss = 0, huge = 0;
  char *field = strstr(text, "\nRss:");
  require(field != NULL && sscanf(field, "\nRss: %zu", &rss) == 1);
  field = strstr(text, "\nAnonHugePages:");
  require(field != NULL && sscanf(field, "\nAnonHugePages: %zu", &huge) == 1);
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

int main(void) {
  if (allocation_provider() == NULL) {
    return EXIT_FAILURE;
  }
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  require(page != 0 && page <= 65536);
  require(setvbuf(stdout, NULL, _IONBF, 0) == 0);
  memset(pointers, 0, sizeof(pointers));
  puts("stage,live_requested_bytes,minor_faults,major_faults_total,rss_kib,"
       "peak_rss_kib,anon_huge_kib");
  report("baseline", 0, faults());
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
