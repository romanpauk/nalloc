#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define NALLOC_PRELOAD_BENCHMARK_BATCH_MAX ((size_t)1024U)
#define NALLOC_PRELOAD_BENCHMARK_WARMUP_PAIRS UINT64_C(1048576)
#define NALLOC_PRELOAD_BENCHMARK_DEFAULT_ROUNDS UINT64_C(20000)
#define NALLOC_PRELOAD_BENCHMARK_DEFAULT_SIZE ((size_t)64U)
#define NALLOC_PRELOAD_BENCHMARK_DEFAULT_BATCH                                 \
  NALLOC_PRELOAD_BENCHMARK_BATCH_MAX

static volatile uintptr_t nalloc_preload_benchmark_sink;

static int parse_size(const char *text, size_t *value) {
  char *end = NULL;
  errno = 0;
  const uintmax_t parsed = strtoumax(text, &end, 10);
  if (errno != 0 || end == text || *end != '\0' || parsed == 0U ||
      parsed > SIZE_MAX) {
    return 0;
  }
  *value = (size_t)parsed;
  return 1;
}

static int parse_rounds(const char *text, uint64_t *value) {
  char *end = NULL;
  errno = 0;
  const uintmax_t parsed = strtoumax(text, &end, 10);
  if (errno != 0 || end == text || *end != '\0' || parsed == 0U ||
      parsed > UINT64_MAX / NALLOC_PRELOAD_BENCHMARK_BATCH_MAX) {
    return 0;
  }
  *value = (uint64_t)parsed;
  return 1;
}

static int parse_batch(const char *text, size_t *value) {
  if (!parse_size(text, value) || *value > NALLOC_PRELOAD_BENCHMARK_BATCH_MAX) {
    return 0;
  }
  return 1;
}

// Workload size and repetition count deliberately follow CLI ordering.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static int run_rounds(size_t size, size_t batch, uint64_t rounds,
                      uintptr_t *checksum) {
  void *pointers[NALLOC_PRELOAD_BENCHMARK_BATCH_MAX];
  uintptr_t accumulated = 0U;
  for (uint64_t round = 0U; round < rounds; ++round) {
    for (size_t index = 0U; index < batch; ++index) {
      pointers[index] = malloc(size);
      if (pointers[index] == NULL) {
        return 0;
      }
      accumulated += (uintptr_t)pointers[index] ^ (uintptr_t)index;
    }
    for (size_t index = 0U; index < batch; ++index) {
      free(pointers[index]);
    }
  }
  *checksum ^= accumulated;
  return 1;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static uint64_t elapsed_nanoseconds(struct timespec begin,
                                    struct timespec end) {
  const uint64_t seconds = (uint64_t)(end.tv_sec - begin.tv_sec);
  const int64_t nanoseconds = (int64_t)end.tv_nsec - (int64_t)begin.tv_nsec;
  if (nanoseconds >= 0) {
    return seconds * UINT64_C(1000000000) + (uint64_t)nanoseconds;
  }
  return (seconds - UINT64_C(1)) * UINT64_C(1000000000) +
         (uint64_t)(nanoseconds + INT64_C(1000000000));
}

int main(int argc, char **argv) {
  size_t size = NALLOC_PRELOAD_BENCHMARK_DEFAULT_SIZE;
  size_t batch = NALLOC_PRELOAD_BENCHMARK_DEFAULT_BATCH;
  uint64_t rounds = NALLOC_PRELOAD_BENCHMARK_DEFAULT_ROUNDS;
  if (argc > 4 || (argc >= 2 && !parse_size(argv[1], &size)) ||
      (argc >= 3 && !parse_rounds(argv[2], &rounds)) ||
      (argc == 4 && !parse_batch(argv[3], &batch)) ||
      rounds > UINT64_MAX / (uint64_t)batch) {
    return 1;
  }

  uintptr_t checksum = 0U;
  const uint64_t warmup_rounds =
      (NALLOC_PRELOAD_BENCHMARK_WARMUP_PAIRS + (uint64_t)batch - UINT64_C(1)) /
      (uint64_t)batch;
  if (!run_rounds(size, batch, warmup_rounds, &checksum)) {
    return 2;
  }
  struct timespec begin = {0};
  struct timespec end = {0};
  if (clock_gettime(CLOCK_MONOTONIC, &begin) != 0 ||
      !run_rounds(size, batch, rounds, &checksum) ||
      clock_gettime(CLOCK_MONOTONIC, &end) != 0) {
    return 3;
  }
  nalloc_preload_benchmark_sink = checksum;
  const uint64_t elapsed = elapsed_nanoseconds(begin, end);
  const uint64_t pairs = rounds * (uint64_t)batch;
  const double nanoseconds_per_pair = (double)elapsed / (double)pairs;
  (void)printf("workload=batched_local size=%zu batch=%zu pairs=%" PRIu64
               " elapsed_ns=%" PRIu64 " ns_per_pair=%.3f checksum=%" PRIuPTR
               "\n",
               size, batch, pairs, elapsed, nanoseconds_per_pair, checksum);
  return 0;
}
