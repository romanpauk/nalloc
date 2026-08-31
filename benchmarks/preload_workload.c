#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "nalloc/nalloc.h"

#define NALLOC_PRELOAD_BATCH_MAX ((size_t)1024U)
#define NALLOC_PRELOAD_SIZE_COUNT_MAX ((size_t)16U)
#define NALLOC_PRELOAD_THREAD_COUNT_MAX ((size_t)64U)
#define NALLOC_PRELOAD_REMOTE_LANE_COUNT ((size_t)4U)
#define NALLOC_PRELOAD_REMOTE_SPIN_LIMIT UINT32_C(256)
#define NALLOC_PRELOAD_WARMUP_PAIRS UINT64_C(1048576)
#define NALLOC_PRELOAD_WARMUP_BYTES UINT64_C(1073741824)
#define NALLOC_PRELOAD_LIVE_BYTES_MAX UINT64_C(17179869184)
#define NALLOC_PRELOAD_REQUEST_BYTES_MAX UINT64_C(1073741824)
#define NALLOC_PRELOAD_DEFAULT_ROUNDS UINT64_C(20000)
#define NALLOC_PRELOAD_DEFAULT_SIZE ((size_t)64U)
#define NALLOC_PRELOAD_DEFAULT_BATCH NALLOC_PRELOAD_BATCH_MAX
#define NALLOC_PRELOAD_PURGE_TRANSITIONS_MAX UINT32_C(16)

typedef enum {
  NALLOC_WORKLOAD_LOCAL_FIFO = 0,
  NALLOC_WORKLOAD_LOCAL_LIFO,
  NALLOC_WORKLOAD_LOCAL_FIFO_TOUCH,
  NALLOC_WORKLOAD_LOCAL_LIFO_TOUCH,
  NALLOC_WORKLOAD_PHASE_CHANGE_TOUCH,
  NALLOC_WORKLOAD_PHASE_CYCLE_TOUCH,
  NALLOC_WORKLOAD_REMOTE_FREE,
  NALLOC_WORKLOAD_THREAD_LOCAL,
  NALLOC_WORKLOAD_MIXED_LIFETIME,
} nalloc_workload_kind;

typedef struct {
  nalloc_workload_kind kind;
  size_t sizes[NALLOC_PRELOAD_SIZE_COUNT_MAX];
  size_t size_count;
  size_t slot_sizes[NALLOC_PRELOAD_BATCH_MAX];
  uint16_t churn_slots[NALLOC_PRELOAD_BATCH_MAX];
  size_t churn_count;
  size_t batch;
  size_t threads;
  size_t page_size;
  uint64_t rounds;
  uint64_t warmup_pair_budget;
  uint64_t warmup_byte_budget;
  uint64_t warmup_rounds;
  uint64_t live_bytes;
} nalloc_workload_config;

typedef struct {
  uint64_t elapsed_ns;
  uint64_t pairs;
  uintptr_t checksum;
  uint64_t minor_faults;
  uint64_t major_faults;
  uint64_t rss_initial_kib;
  uint64_t rss_before_timed_kib;
  uint64_t rss_after_timed_kib;
  uint64_t rss_after_cleanup_kib;
  uint64_t max_rss_kib;
  uint64_t purge_before_ns;
  uint64_t purge_total_ns;
  uint32_t purge_steps;
  int purge_status;
} nalloc_workload_result;

_Static_assert(NALLOC_PRELOAD_BATCH_MAX - 1U <= UINT16_MAX,
               "every batch slot must fit the compact churn index");
_Static_assert((NALLOC_PRELOAD_REMOTE_LANE_COUNT &
                (NALLOC_PRELOAD_REMOTE_LANE_COUNT - 1U)) == 0U,
               "remote lane selection requires a power-of-two count");
#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(nalloc_workload_config) == 10456U,
               "64-bit workload configuration footprint changed");
#endif

typedef struct {
  struct rusage usage;
  uint64_t rss_kib;
} nalloc_metric_snapshot;

typedef int (*nalloc_local_phase)(const nalloc_workload_config *, uint64_t,
                                  uintptr_t *);
typedef int (*nalloc_purge_function)(void);

typedef struct {
  nalloc_local_phase warmup;
  nalloc_local_phase timed;
} nalloc_local_phases;

_Static_assert(sizeof(nalloc_purge_function) == sizeof(void *),
               "dynamic purge symbol must fit one function pointer");

static volatile uintptr_t nalloc_preload_benchmark_sink;
static nalloc_purge_function nalloc_preload_purge;

static void nalloc_usage(const char *program) {
  (void)fprintf(
      stderr,
      "usage: %s [MODE] [SIZES] [ROUNDS] [BATCH] [THREADS]\n"
      "       %s [SIZE] [ROUNDS] [BATCH]  # legacy local-fifo form\n"
      "modes: local-fifo local-lifo local-fifo-touch local-lifo-touch\n"
      "       phase-change-touch phase-cycle-touch remote-free thread-local\n"
      "       mixed-lifetime\n"
      "SIZES is one byte size or a comma-separated list of at most 16 sizes.\n",
      program, program);
}

static int nalloc_parse_u64(const char *text, uint64_t maximum,
                            uint64_t *value) {
  char *end = NULL;
  errno = 0;
  const uintmax_t parsed = strtoumax(text, &end, 10);
  if (errno != 0 || end == text || *end != '\0' || parsed == 0U ||
      parsed > maximum) {
    return 0;
  }
  *value = (uint64_t)parsed;
  return 1;
}

static int nalloc_parse_size_list(const char *text,
                                  nalloc_workload_config *config) {
  const char *cursor = text;
  size_t count = 0U;
  while (*cursor != '\0') {
    if (count == NALLOC_PRELOAD_SIZE_COUNT_MAX) {
      return 0;
    }
    char *end = NULL;
    errno = 0;
    const uintmax_t parsed = strtoumax(cursor, &end, 10);
    if (errno != 0 || end == cursor || parsed == 0U ||
        parsed > NALLOC_PRELOAD_REQUEST_BYTES_MAX ||
        parsed > (uintmax_t)SIZE_MAX || (*end != ',' && *end != '\0')) {
      return 0;
    }
    config->sizes[count++] = (size_t)parsed;
    if (*end == '\0') {
      break;
    }
    cursor = end + 1;
    if (*cursor == '\0') {
      return 0;
    }
  }
  config->size_count = count;
  return count != 0U;
}

static int nalloc_workload_from_name(const char *name,
                                     nalloc_workload_kind *kind) {
  static const struct {
    const char *name;
    nalloc_workload_kind kind;
  } modes[] = {
      {"local-fifo", NALLOC_WORKLOAD_LOCAL_FIFO},
      {"local-lifo", NALLOC_WORKLOAD_LOCAL_LIFO},
      {"local-fifo-touch", NALLOC_WORKLOAD_LOCAL_FIFO_TOUCH},
      {"local-lifo-touch", NALLOC_WORKLOAD_LOCAL_LIFO_TOUCH},
      {"phase-change-touch", NALLOC_WORKLOAD_PHASE_CHANGE_TOUCH},
      {"phase-cycle-touch", NALLOC_WORKLOAD_PHASE_CYCLE_TOUCH},
      {"remote-free", NALLOC_WORKLOAD_REMOTE_FREE},
      {"thread-local", NALLOC_WORKLOAD_THREAD_LOCAL},
      {"mixed-lifetime", NALLOC_WORKLOAD_MIXED_LIFETIME},
  };
  for (size_t index = 0U; index < sizeof(modes) / sizeof(modes[0]); ++index) {
    if (strcmp(name, modes[index].name) == 0) {
      *kind = modes[index].kind;
      return 1;
    }
  }
  return 0;
}

static const char *nalloc_workload_name(nalloc_workload_kind kind) {
  switch (kind) {
  case NALLOC_WORKLOAD_LOCAL_FIFO:
    return "local-fifo";
  case NALLOC_WORKLOAD_LOCAL_LIFO:
    return "local-lifo";
  case NALLOC_WORKLOAD_LOCAL_FIFO_TOUCH:
    return "local-fifo-touch";
  case NALLOC_WORKLOAD_LOCAL_LIFO_TOUCH:
    return "local-lifo-touch";
  case NALLOC_WORKLOAD_PHASE_CHANGE_TOUCH:
    return "phase-change-touch";
  case NALLOC_WORKLOAD_PHASE_CYCLE_TOUCH:
    return "phase-cycle-touch";
  case NALLOC_WORKLOAD_REMOTE_FREE:
    return "remote-free";
  case NALLOC_WORKLOAD_THREAD_LOCAL:
    return "thread-local";
  case NALLOC_WORKLOAD_MIXED_LIFETIME:
    return "mixed-lifetime";
  }
  return "invalid";
}

static int nalloc_u64_add(uint64_t left, uint64_t right, uint64_t *result) {
  if (left > UINT64_MAX - right) {
    return 0;
  }
  *result = left + right;
  return 1;
}

static int nalloc_u64_multiply(uint64_t left, uint64_t right,
                               uint64_t *result) {
  if (left != 0U && right > UINT64_MAX / left) {
    return 0;
  }
  *result = left * right;
  return 1;
}

static int nalloc_prepare_config(nalloc_workload_config *config) {
  const int phase_change = config->kind == NALLOC_WORKLOAD_PHASE_CHANGE_TOUCH;
  const int phase_cycle = config->kind == NALLOC_WORKLOAD_PHASE_CYCLE_TOUCH;
  if ((phase_change != 0 || phase_cycle != 0) && config->size_count != 2U) {
    return 0;
  }
  const size_t phase_live_size =
      phase_cycle != 0 && config->sizes[0] > config->sizes[1]
          ? config->sizes[0]
          : config->sizes[1];
  uint64_t bytes_per_batch = 0U;
  for (size_t index = 0U; index < config->batch; ++index) {
    const size_t request =
        phase_change != 0
            ? config->sizes[1]
            : (phase_cycle != 0 ? phase_live_size
                                : config->sizes[index % config->size_count]);
    config->slot_sizes[index] = request;
    if (!nalloc_u64_add(bytes_per_batch, (uint64_t)request, &bytes_per_batch)) {
      return 0;
    }
  }

  config->churn_count = 0U;
  for (size_t index = 0U; index < config->batch; ++index) {
    if ((index & (size_t)3U) != 0U) {
      config->churn_slots[config->churn_count++] = (uint16_t)index;
    }
  }
  if (config->kind == NALLOC_WORKLOAD_MIXED_LIFETIME &&
      config->churn_count == 0U) {
    return 0;
  }

  uint64_t live_multiplier = 1U;
  uint64_t warmup_multiplier = 1U;
  if (config->kind == NALLOC_WORKLOAD_REMOTE_FREE) {
    live_multiplier = NALLOC_PRELOAD_REMOTE_LANE_COUNT;
  } else if (config->kind == NALLOC_WORKLOAD_THREAD_LOCAL) {
    live_multiplier = (uint64_t)config->threads;
    warmup_multiplier = (uint64_t)config->threads;
  }
  if (!nalloc_u64_multiply(bytes_per_batch, live_multiplier,
                           &config->live_bytes) ||
      config->live_bytes > NALLOC_PRELOAD_LIVE_BYTES_MAX) {
    return 0;
  }

  uint64_t pairs_per_round = (uint64_t)config->batch;
  if (config->kind == NALLOC_WORKLOAD_THREAD_LOCAL) {
    if (!nalloc_u64_multiply(pairs_per_round, (uint64_t)config->threads,
                             &pairs_per_round)) {
      return 0;
    }
  } else if (config->kind == NALLOC_WORKLOAD_MIXED_LIFETIME) {
    pairs_per_round = (uint64_t)config->churn_count;
  } else if (phase_cycle != 0 &&
             !nalloc_u64_multiply(pairs_per_round, UINT64_C(2),
                                  &pairs_per_round)) {
    return 0;
  }
  uint64_t ignored_pairs = 0U;
  if (!nalloc_u64_multiply(config->rounds, pairs_per_round, &ignored_pairs)) {
    return 0;
  }

  uint64_t warmup_bytes_per_round = 0U;
  uint64_t warmup_batch_bytes = bytes_per_batch;
  uint64_t warmup_batch_count = warmup_multiplier;
  if (phase_change != 0) {
    warmup_batch_bytes = (uint64_t)config->sizes[0];
    warmup_batch_count = (uint64_t)config->batch;
  } else if (phase_cycle != 0) {
    if (!nalloc_u64_add((uint64_t)config->sizes[0], (uint64_t)config->sizes[1],
                        &warmup_batch_bytes)) {
      return 0;
    }
    warmup_batch_count = (uint64_t)config->batch;
  }
  if (!nalloc_u64_multiply(warmup_batch_bytes, warmup_batch_count,
                           &warmup_bytes_per_round) ||
      warmup_bytes_per_round == 0U) {
    return 0;
  }
  const uint64_t pair_limited =
      config->warmup_pair_budget / pairs_per_round +
      (config->warmup_pair_budget % pairs_per_round != 0U ? UINT64_C(1)
                                                          : UINT64_C(0));
  uint64_t byte_limited = config->warmup_byte_budget / warmup_bytes_per_round;
  if (byte_limited == 0U) {
    byte_limited = 1U;
  }
  config->warmup_rounds =
      pair_limited < byte_limited ? pair_limited : byte_limited;
  return 1;
}

static int nalloc_parse_arguments(int argc, char **argv,
                                  nalloc_workload_config *config) {
  *config = (nalloc_workload_config){
      .kind = NALLOC_WORKLOAD_LOCAL_FIFO,
      .sizes = {NALLOC_PRELOAD_DEFAULT_SIZE},
      .size_count = 1U,
      .batch = NALLOC_PRELOAD_DEFAULT_BATCH,
      .threads = 1U,
      .rounds = NALLOC_PRELOAD_DEFAULT_ROUNDS,
      .warmup_pair_budget = NALLOC_PRELOAD_WARMUP_PAIRS,
      .warmup_byte_budget = NALLOC_PRELOAD_WARMUP_BYTES,
  };
  if (argc == 2 &&
      (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
    nalloc_usage(argv[0]);
    return 2;
  }

  int argument = 1;
  int mode_first = 0;
  if (argument < argc &&
      nalloc_workload_from_name(argv[argument], &config->kind)) {
    ++argument;
    mode_first = 1;
    config->threads = config->kind == NALLOC_WORKLOAD_REMOTE_FREE ? 2U : 1U;
  }
  const int maximum_arguments = mode_first != 0 ? 6 : 4;
  if (argc > maximum_arguments) {
    return 0;
  }
  if (argument < argc) {
    if (!nalloc_parse_size_list(argv[argument], config)) {
      return 0;
    }
    ++argument;
  }
  uint64_t parsed = 0U;
  if (argument < argc) {
    if (!nalloc_parse_u64(argv[argument++], UINT64_MAX, &parsed)) {
      return 0;
    }
    config->rounds = parsed;
  }
  if (argument < argc) {
    if (!nalloc_parse_u64(argv[argument++], NALLOC_PRELOAD_BATCH_MAX,
                          &parsed)) {
      return 0;
    }
    config->batch = (size_t)parsed;
  }
  if (argument < argc) {
    if (!mode_first ||
        !nalloc_parse_u64(argv[argument++], NALLOC_PRELOAD_THREAD_COUNT_MAX,
                          &parsed)) {
      return 0;
    }
    config->threads = (size_t)parsed;
  }
  if (argument != argc ||
      (config->kind == NALLOC_WORKLOAD_REMOTE_FREE && config->threads != 2U) ||
      (config->kind != NALLOC_WORKLOAD_REMOTE_FREE &&
       config->kind != NALLOC_WORKLOAD_THREAD_LOCAL && config->threads != 1U)) {
    return 0;
  }

  const long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0 || (uintmax_t)page_size > SIZE_MAX) {
    return 0;
  }
  config->page_size = (size_t)page_size;
  const char *const warmup_pairs = getenv("NALLOC_BENCHMARK_WARMUP_PAIRS");
  const char *const warmup_bytes = getenv("NALLOC_BENCHMARK_WARMUP_BYTES");
  if ((warmup_pairs != NULL &&
       !nalloc_parse_u64(warmup_pairs, UINT64_MAX,
                         &config->warmup_pair_budget)) ||
      (warmup_bytes != NULL &&
       !nalloc_parse_u64(warmup_bytes, UINT64_MAX,
                         &config->warmup_byte_budget))) {
    return 0;
  }
  return nalloc_prepare_config(config);
}

static uint64_t nalloc_elapsed_ns(struct timespec begin, struct timespec end) {
  const uint64_t seconds = (uint64_t)(end.tv_sec - begin.tv_sec);
  const int64_t nanoseconds = (int64_t)end.tv_nsec - (int64_t)begin.tv_nsec;
  if (nanoseconds >= 0) {
    return seconds * UINT64_C(1000000000) + (uint64_t)nanoseconds;
  }
  return (seconds - UINT64_C(1)) * UINT64_C(1000000000) +
         (uint64_t)(nanoseconds + INT64_C(1000000000));
}

static uint64_t nalloc_current_rss_kib(size_t page_size) {
  const int descriptor = open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return 0U;
  }
  char buffer[128];
  const ssize_t length = read(descriptor, buffer, sizeof(buffer) - 1U);
  (void)close(descriptor);
  if (length <= 0) {
    return 0U;
  }
  buffer[(size_t)length] = '\0';
  char *cursor = buffer;
  errno = 0;
  (void)strtoumax(cursor, &cursor, 10);
  if (errno != 0 || *cursor != ' ') {
    return 0U;
  }
  while (*cursor == ' ') {
    ++cursor;
  }
  errno = 0;
  const uintmax_t resident_pages = strtoumax(cursor, &cursor, 10);
  if (errno != 0 || resident_pages > UINT64_MAX / (uint64_t)page_size) {
    return 0U;
  }
  return ((uint64_t)resident_pages * (uint64_t)page_size) / UINT64_C(1024);
}

static int
nalloc_metric_snapshot_read_before(size_t page_size,
                                   nalloc_metric_snapshot *snapshot) {
  struct timespec clock_warmup = {0};
  if (clock_gettime(CLOCK_MONOTONIC, &clock_warmup) != 0) {
    return 0;
  }
  snapshot->rss_kib = nalloc_current_rss_kib(page_size);
  return getrusage(RUSAGE_SELF, &snapshot->usage) == 0;
}

static int nalloc_metric_snapshot_read_after(size_t page_size,
                                             nalloc_metric_snapshot *snapshot) {
  if (getrusage(RUSAGE_SELF, &snapshot->usage) != 0) {
    return 0;
  }
  snapshot->rss_kib = nalloc_current_rss_kib(page_size);
  return 1;
}

static uint64_t nalloc_nonnegative_difference(long after, long before) {
  return after >= before ? (uint64_t)(after - before) : 0U;
}

static void nalloc_record_metrics(const nalloc_metric_snapshot *before,
                                  const nalloc_metric_snapshot *after,
                                  nalloc_workload_result *result) {
  result->minor_faults = nalloc_nonnegative_difference(after->usage.ru_minflt,
                                                       before->usage.ru_minflt);
  result->major_faults = nalloc_nonnegative_difference(after->usage.ru_majflt,
                                                       before->usage.ru_majflt);
  result->max_rss_kib =
      after->usage.ru_maxrss > 0 ? (uint64_t)after->usage.ru_maxrss : 0U;
  result->rss_before_timed_kib = before->rss_kib;
  result->rss_after_timed_kib = after->rss_kib;
}

static int nalloc_prepare_purge(void) {
  const char *const requested = getenv("NALLOC_BENCHMARK_PURGE_BETWEEN_PHASES");
  if (requested == NULL) {
    return 1;
  }
  if (strcmp(requested, "1") != 0) {
    return 0;
  }
  void *const symbol = dlsym(RTLD_DEFAULT, "nalloc_purge");
  if (symbol == NULL) {
    return 0;
  }
  memcpy((void *)&nalloc_preload_purge, (const void *)&symbol,
         sizeof(nalloc_preload_purge));
  return nalloc_preload_purge != NULL;
}

static int nalloc_purge_between_phases(nalloc_workload_result *result) {
  if (nalloc_preload_purge == NULL) {
    return 1;
  }
  struct timespec begin = {0};
  if (clock_gettime(CLOCK_MONOTONIC, &begin) != 0) {
    return 0;
  }
  for (uint32_t step = 0U; step < NALLOC_PRELOAD_PURGE_TRANSITIONS_MAX;
       ++step) {
    const int status = nalloc_preload_purge();
    ++result->purge_steps;
    result->purge_status = status;
    if (status == NALLOC_PURGE_COMPLETE) {
      struct timespec end = {0};
      uint64_t accumulated = 0U;
      if (clock_gettime(CLOCK_MONOTONIC, &end) != 0 ||
          !nalloc_u64_add(result->purge_total_ns, nalloc_elapsed_ns(begin, end),
                          &accumulated)) {
        return 0;
      }
      result->purge_total_ns = accumulated;
      return 1;
    }
    if (status != NALLOC_PURGE_PENDING) {
      return 0;
    }
  }
  return 0;
}

static void nalloc_touch_pages(size_t size, void *pointer, size_t page_size) {
  volatile unsigned char *const bytes = (volatile unsigned char *)pointer;
  bytes[0] = 0U;
  const size_t first_page_boundary =
      page_size - ((uintptr_t)pointer % page_size);
  for (size_t offset = first_page_boundary; offset < size;
       offset += page_size) {
    bytes[offset] = (unsigned char)offset;
  }
}

static int nalloc_allocate_batch(const nalloc_workload_config *config,
                                 void **pointers, uintptr_t *checksum,
                                 size_t batch) {
  uintptr_t accumulated = *checksum;
  for (size_t index = 0U; index < batch; ++index) {
    void *const pointer = malloc(config->slot_sizes[index]);
    if (pointer == NULL) {
      for (size_t cleanup = 0U; cleanup < index; ++cleanup) {
        free(pointers[cleanup]);
      }
      return 0;
    }
    pointers[index] = pointer;
    accumulated += (uintptr_t)pointer ^ (uintptr_t)index;
  }
  *checksum = accumulated;
  return 1;
}

static int nalloc_allocate_batch_touch(const nalloc_workload_config *config,
                                       void **pointers, uintptr_t *checksum,
                                       size_t batch) {
  uintptr_t accumulated = *checksum;
  const size_t page_size = config->page_size;
  for (size_t index = 0U; index < batch; ++index) {
    void *const pointer = malloc(config->slot_sizes[index]);
    if (pointer == NULL) {
      for (size_t cleanup = 0U; cleanup < index; ++cleanup) {
        free(pointers[cleanup]);
      }
      return 0;
    }
    pointers[index] = pointer;
    nalloc_touch_pages(config->slot_sizes[index], pointer, page_size);
    accumulated += (uintptr_t)pointer ^ (uintptr_t)index;
  }
  *checksum = accumulated;
  return 1;
}

static int
nalloc_allocate_uniform_batch_touch(const nalloc_workload_config *config,
                                    void **pointers, uintptr_t *checksum,
                                    size_t request) {
  uintptr_t accumulated = *checksum;
  const size_t batch = config->batch;
  for (size_t index = 0U; index < batch; ++index) {
    void *const pointer = malloc(request);
    if (pointer == NULL) {
      for (size_t cleanup = 0U; cleanup < index; ++cleanup) {
        free(pointers[cleanup]);
      }
      return 0;
    }
    pointers[index] = pointer;
    nalloc_touch_pages(request, pointer, config->page_size);
    accumulated += (uintptr_t)pointer ^ (uintptr_t)index;
  }
  *checksum = accumulated;
  return 1;
}

static void nalloc_free_fifo(void **pointers, size_t batch) {
  for (size_t index = 0U; index < batch; ++index) {
    free(pointers[index]);
  }
}

static void nalloc_free_lifo(void **pointers, size_t batch) {
  for (size_t index = batch; index != 0U; --index) {
    free(pointers[index - 1U]);
  }
}

static int nalloc_local_fifo(const nalloc_workload_config *config,
                             uint64_t rounds, uintptr_t *checksum) {
  void *pointers[NALLOC_PRELOAD_BATCH_MAX];
  uintptr_t accumulated = 0U;
  const size_t batch = config->batch;
  for (uint64_t round = 0U; round < rounds; ++round) {
    if (!nalloc_allocate_batch(config, pointers, &accumulated, batch)) {
      return 0;
    }
    nalloc_free_fifo(pointers, batch);
  }
  *checksum += accumulated;
  return 1;
}

static int nalloc_local_lifo(const nalloc_workload_config *config,
                             uint64_t rounds, uintptr_t *checksum) {
  void *pointers[NALLOC_PRELOAD_BATCH_MAX];
  uintptr_t accumulated = 0U;
  const size_t batch = config->batch;
  for (uint64_t round = 0U; round < rounds; ++round) {
    if (!nalloc_allocate_batch(config, pointers, &accumulated, batch)) {
      return 0;
    }
    nalloc_free_lifo(pointers, batch);
  }
  *checksum += accumulated;
  return 1;
}

static int nalloc_local_fifo_touch(const nalloc_workload_config *config,
                                   uint64_t rounds, uintptr_t *checksum) {
  void *pointers[NALLOC_PRELOAD_BATCH_MAX];
  uintptr_t accumulated = 0U;
  const size_t batch = config->batch;
  for (uint64_t round = 0U; round < rounds; ++round) {
    if (!nalloc_allocate_batch_touch(config, pointers, &accumulated, batch)) {
      return 0;
    }
    nalloc_free_fifo(pointers, batch);
  }
  *checksum += accumulated;
  return 1;
}

static int nalloc_local_lifo_touch(const nalloc_workload_config *config,
                                   uint64_t rounds, uintptr_t *checksum) {
  void *pointers[NALLOC_PRELOAD_BATCH_MAX];
  uintptr_t accumulated = 0U;
  const size_t batch = config->batch;
  for (uint64_t round = 0U; round < rounds; ++round) {
    if (!nalloc_allocate_batch_touch(config, pointers, &accumulated, batch)) {
      return 0;
    }
    nalloc_free_lifo(pointers, batch);
  }
  *checksum += accumulated;
  return 1;
}

static int nalloc_phase_change_warmup(const nalloc_workload_config *config,
                                      uint64_t rounds, uintptr_t *checksum) {
  void *pointers[NALLOC_PRELOAD_BATCH_MAX];
  uintptr_t accumulated = 0U;
  for (uint64_t round = 0U; round < rounds; ++round) {
    if (!nalloc_allocate_uniform_batch_touch(config, pointers, &accumulated,
                                             config->sizes[0])) {
      return 0;
    }
    nalloc_free_fifo(pointers, config->batch);
  }
  *checksum += accumulated;
  return 1;
}

static int nalloc_phase_cycle_touch(const nalloc_workload_config *config,
                                    uint64_t rounds, uintptr_t *checksum) {
  void *pointers[NALLOC_PRELOAD_BATCH_MAX];
  uintptr_t accumulated = 0U;
  for (uint64_t round = 0U; round < rounds; ++round) {
    for (size_t phase = 0U; phase < 2U; ++phase) {
      if (!nalloc_allocate_uniform_batch_touch(config, pointers, &accumulated,
                                               config->sizes[phase])) {
        return 0;
      }
      nalloc_free_fifo(pointers, config->batch);
    }
  }
  *checksum += accumulated;
  return 1;
}

static int nalloc_execute_local_phases(const nalloc_workload_config *config,
                                       nalloc_local_phases phases,
                                       nalloc_workload_result *result) {
  result->rss_initial_kib = nalloc_current_rss_kib(config->page_size);
  if (!phases.warmup(config, config->warmup_rounds, &result->checksum) ||
      !nalloc_purge_between_phases(result)) {
    return 0;
  }
  result->purge_before_ns = result->purge_total_ns;
  nalloc_metric_snapshot before;
  nalloc_metric_snapshot after;
  struct timespec begin = {0};
  struct timespec end = {0};
  if (!nalloc_metric_snapshot_read_before(config->page_size, &before) ||
      clock_gettime(CLOCK_MONOTONIC, &begin) != 0 ||
      !phases.timed(config, config->rounds, &result->checksum) ||
      clock_gettime(CLOCK_MONOTONIC, &end) != 0 ||
      !nalloc_metric_snapshot_read_after(config->page_size, &after)) {
    return 0;
  }
  result->elapsed_ns = nalloc_elapsed_ns(begin, end);
  result->pairs = config->rounds * (uint64_t)config->batch;
  nalloc_record_metrics(&before, &after, result);
  if (!nalloc_purge_between_phases(result)) {
    return 0;
  }
  result->rss_after_cleanup_kib = nalloc_current_rss_kib(config->page_size);
  return 1;
}

static int nalloc_execute_local(const nalloc_workload_config *config,
                                nalloc_local_phase phase,
                                nalloc_workload_result *result) {
  const nalloc_local_phases phases = {phase, phase};
  return nalloc_execute_local_phases(config, phases, result);
}

static int nalloc_execute_phase_cycle(const nalloc_workload_config *config,
                                      nalloc_workload_result *result) {
  if (!nalloc_execute_local(config, nalloc_phase_cycle_touch, result)) {
    return 0;
  }
  result->pairs *= UINT64_C(2);
  return 1;
}

static void nalloc_free_nonnull(void **pointers, size_t count) {
  for (size_t index = 0U; index < count; ++index) {
    free(pointers[index]);
    pointers[index] = NULL;
  }
}

static int nalloc_mixed_lifetime_phase(const nalloc_workload_config *config,
                                       void **pointers, uint64_t rounds,
                                       uintptr_t *checksum) {
  uintptr_t accumulated = *checksum;
  const size_t churn_count = config->churn_count;
  const uint16_t *const churn_slots = config->churn_slots;
  const size_t *const slot_sizes = config->slot_sizes;
  const size_t page_size = config->page_size;
  for (uint64_t round = 0U; round < rounds; ++round) {
    for (size_t churn = 0U; churn < churn_count; ++churn) {
      const size_t slot = churn_slots[churn];
      free(pointers[slot]);
    }
    for (size_t churn = 0U; churn < churn_count; ++churn) {
      const size_t slot = churn_slots[churn];
      void *const pointer = malloc(slot_sizes[slot]);
      if (pointer == NULL) {
        for (size_t missing = churn; missing < churn_count; ++missing) {
          pointers[churn_slots[missing]] = NULL;
        }
        return 0;
      }
      pointers[slot] = pointer;
      nalloc_touch_pages(slot_sizes[slot], pointer, page_size);
      accumulated += (uintptr_t)pointer ^ (uintptr_t)slot;
    }
  }
  *checksum = accumulated;
  return 1;
}

static int nalloc_execute_mixed_lifetime(const nalloc_workload_config *config,
                                         nalloc_workload_result *result) {
  void *pointers[NALLOC_PRELOAD_BATCH_MAX] = {0};
  result->rss_initial_kib = nalloc_current_rss_kib(config->page_size);
  if (!nalloc_allocate_batch_touch(config, pointers, &result->checksum,
                                   config->batch) ||
      !nalloc_mixed_lifetime_phase(config, pointers, config->warmup_rounds,
                                   &result->checksum)) {
    nalloc_free_nonnull(pointers, config->batch);
    return 0;
  }
  nalloc_metric_snapshot before;
  nalloc_metric_snapshot after;
  struct timespec begin = {0};
  struct timespec end = {0};
  if (!nalloc_metric_snapshot_read_before(config->page_size, &before) ||
      clock_gettime(CLOCK_MONOTONIC, &begin) != 0 ||
      !nalloc_mixed_lifetime_phase(config, pointers, config->rounds,
                                   &result->checksum) ||
      clock_gettime(CLOCK_MONOTONIC, &end) != 0 ||
      !nalloc_metric_snapshot_read_after(config->page_size, &after)) {
    nalloc_free_nonnull(pointers, config->batch);
    return 0;
  }
  result->elapsed_ns = nalloc_elapsed_ns(begin, end);
  result->pairs = config->rounds * (uint64_t)config->churn_count;
  nalloc_record_metrics(&before, &after, result);
  nalloc_free_nonnull(pointers, config->batch);
  result->rss_after_cleanup_kib = nalloc_current_rss_kib(config->page_size);
  return 1;
}

typedef struct {
  _Alignas(64) atomic_uint state;
  size_t count;
  int failed;
  void *pointers[NALLOC_PRELOAD_BATCH_MAX];
} nalloc_remote_lane;

_Static_assert(_Alignof(nalloc_remote_lane) >= 64U,
               "remote lanes must start on distinct cache lines");
#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(nalloc_remote_lane) == 8256U,
               "64-bit remote lane footprint changed");
#endif

typedef struct {
  const nalloc_workload_config *config;
  nalloc_remote_lane lanes[NALLOC_PRELOAD_REMOTE_LANE_COUNT];
  pthread_barrier_t barrier;
  atomic_int launch;
  atomic_int failed;
  uintptr_t producer_checksum;
} nalloc_remote_context;

static unsigned nalloc_remote_wait(nalloc_remote_lane *lane,
                                   unsigned expected) {
  uint32_t spins = 0U;
  unsigned observed = atomic_load_explicit(&lane->state, memory_order_acquire);
  while (observed != expected) {
    ++spins;
    if (spins == NALLOC_PRELOAD_REMOTE_SPIN_LIMIT) {
      (void)sched_yield();
      spins = 0U;
    }
    observed = atomic_load_explicit(&lane->state, memory_order_acquire);
  }
  return observed;
}

static int nalloc_barrier_wait(pthread_barrier_t *barrier) {
  const int result = pthread_barrier_wait(barrier);
  return result == 0 || result == PTHREAD_BARRIER_SERIAL_THREAD;
}

static int nalloc_remote_produce(nalloc_remote_context *context,
                                 uint64_t rounds) {
  uintptr_t accumulated = context->producer_checksum;
  const nalloc_workload_config *const config = context->config;
  const size_t batch = config->batch;
  for (uint64_t round = 0U; round < rounds; ++round) {
    nalloc_remote_lane *const lane =
        &context
             ->lanes[(size_t)round & (NALLOC_PRELOAD_REMOTE_LANE_COUNT - 1U)];
    (void)nalloc_remote_wait(lane, 0U);
    size_t count = 0U;
    for (; count < batch; ++count) {
      void *const pointer = malloc(config->slot_sizes[count]);
      if (pointer == NULL) {
        break;
      }
      lane->pointers[count] = pointer;
      accumulated += (uintptr_t)pointer ^ (uintptr_t)count;
    }
    lane->count = count;
    lane->failed = count != batch;
    atomic_store_explicit(&lane->state, 1U, memory_order_release);
    if (lane->failed != 0) {
      context->producer_checksum = accumulated;
      atomic_store_explicit(&context->failed, 1, memory_order_release);
      (void)nalloc_remote_wait(lane, 0U);
      return 0;
    }
  }
  context->producer_checksum = accumulated;
  return 1;
}

static int nalloc_remote_consume(nalloc_remote_context *context,
                                 uint64_t rounds) {
  for (uint64_t round = 0U; round < rounds; ++round) {
    nalloc_remote_lane *const lane =
        &context
             ->lanes[(size_t)round & (NALLOC_PRELOAD_REMOTE_LANE_COUNT - 1U)];
    (void)nalloc_remote_wait(lane, 1U);
    for (size_t index = 0U; index < lane->count; ++index) {
      free(lane->pointers[index]);
    }
    const int failed = lane->failed;
    atomic_store_explicit(&lane->state, 0U, memory_order_release);
    if (failed != 0) {
      return 0;
    }
  }
  return 1;
}

static int nalloc_wait_for_launch(const atomic_int *launch) {
  int state = atomic_load_explicit(launch, memory_order_acquire);
  while (state == 0) {
    (void)sched_yield();
    state = atomic_load_explicit(launch, memory_order_acquire);
  }
  return state > 0;
}

static void *nalloc_remote_producer_thread(void *opaque) {
  nalloc_remote_context *const context = (nalloc_remote_context *)opaque;
  if (!nalloc_wait_for_launch(&context->launch)) {
    return NULL;
  }
  (void)nalloc_remote_produce(context, context->config->warmup_rounds);
  (void)nalloc_barrier_wait(&context->barrier);
  (void)nalloc_barrier_wait(&context->barrier);
  if (atomic_load_explicit(&context->failed, memory_order_acquire) == 0) {
    (void)nalloc_remote_produce(context, context->config->rounds);
  }
  (void)nalloc_barrier_wait(&context->barrier);
  (void)nalloc_barrier_wait(&context->barrier);
  return NULL;
}

static void *nalloc_remote_consumer_thread(void *opaque) {
  nalloc_remote_context *const context = (nalloc_remote_context *)opaque;
  if (!nalloc_wait_for_launch(&context->launch)) {
    return NULL;
  }
  (void)nalloc_remote_consume(context, context->config->warmup_rounds);
  (void)nalloc_barrier_wait(&context->barrier);
  (void)nalloc_barrier_wait(&context->barrier);
  if (atomic_load_explicit(&context->failed, memory_order_acquire) == 0) {
    (void)nalloc_remote_consume(context, context->config->rounds);
  }
  (void)nalloc_barrier_wait(&context->barrier);
  (void)nalloc_barrier_wait(&context->barrier);
  return NULL;
}

static int nalloc_execute_remote(const nalloc_workload_config *config,
                                 nalloc_workload_result *result) {
  nalloc_remote_context context = {.config = config};
  for (size_t lane = 0U; lane < NALLOC_PRELOAD_REMOTE_LANE_COUNT; ++lane) {
    atomic_init(&context.lanes[lane].state, 0U);
    if (!atomic_is_lock_free(&context.lanes[lane].state)) {
      return 0;
    }
  }
  atomic_init(&context.launch, 0);
  atomic_init(&context.failed, 0);
  if (!atomic_is_lock_free(&context.launch) ||
      !atomic_is_lock_free(&context.failed)) {
    return 0;
  }
  if (pthread_barrier_init(&context.barrier, NULL, 3U) != 0) {
    return 0;
  }

  pthread_t producer;
  pthread_t consumer;
  const int producer_created =
      pthread_create(&producer, NULL, nalloc_remote_producer_thread,
                     &context) == 0;
  const int consumer_created =
      producer_created != 0 &&
      pthread_create(&consumer, NULL, nalloc_remote_consumer_thread,
                     &context) == 0;
  if (consumer_created == 0) {
    atomic_store_explicit(&context.launch, -1, memory_order_release);
    if (producer_created != 0) {
      (void)pthread_join(producer, NULL);
    }
    (void)pthread_barrier_destroy(&context.barrier);
    return 0;
  }

  result->rss_initial_kib = nalloc_current_rss_kib(config->page_size);
  atomic_store_explicit(&context.launch, 1, memory_order_release);
  if (!nalloc_barrier_wait(&context.barrier)) {
    atomic_store_explicit(&context.failed, 1, memory_order_release);
  }
  nalloc_metric_snapshot before;
  nalloc_metric_snapshot after;
  struct timespec begin = {0};
  struct timespec end = {0};
  const int started =
      atomic_load_explicit(&context.failed, memory_order_acquire) == 0 &&
      nalloc_metric_snapshot_read_before(config->page_size, &before) &&
      clock_gettime(CLOCK_MONOTONIC, &begin) == 0;
  if (!nalloc_barrier_wait(&context.barrier) ||
      !nalloc_barrier_wait(&context.barrier)) {
    atomic_store_explicit(&context.failed, 1, memory_order_release);
  }
  const int finished =
      started != 0 && clock_gettime(CLOCK_MONOTONIC, &end) == 0 &&
      nalloc_metric_snapshot_read_after(config->page_size, &after);
  if (!nalloc_barrier_wait(&context.barrier)) {
    atomic_store_explicit(&context.failed, 1, memory_order_release);
  }
  (void)pthread_join(producer, NULL);
  (void)pthread_join(consumer, NULL);
  (void)pthread_barrier_destroy(&context.barrier);
  if (finished == 0 ||
      atomic_load_explicit(&context.failed, memory_order_acquire) != 0) {
    return 0;
  }
  result->elapsed_ns = nalloc_elapsed_ns(begin, end);
  result->pairs = config->rounds * (uint64_t)config->batch;
  result->checksum = context.producer_checksum;
  nalloc_record_metrics(&before, &after, result);
  result->rss_after_cleanup_kib = nalloc_current_rss_kib(config->page_size);
  return 1;
}

typedef struct {
  const nalloc_workload_config *config;
  pthread_barrier_t barrier;
  atomic_int launch;
  atomic_int failed;
} nalloc_thread_local_context;

typedef struct {
  _Alignas(64) nalloc_thread_local_context *context;
  atomic_int prepare;
  atomic_int ready;
  uintptr_t checksum;
} nalloc_thread_local_argument;

_Static_assert(_Alignof(nalloc_thread_local_argument) >= 64U,
               "thread-local results must not share cache lines");
#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(nalloc_thread_local_argument) == 64U,
               "64-bit thread-local argument footprint changed");
#endif

static int nalloc_thread_local_prepare(nalloc_thread_local_argument *argument) {
  const nalloc_workload_config *const config = argument->context->config;
  uintptr_t accumulated = argument->checksum;
  for (size_t index = 0U; index < config->size_count; ++index) {
    void *const pointer = malloc(config->sizes[index]);
    if (pointer == NULL) {
      return 0;
    }
    accumulated += (uintptr_t)pointer ^ (uintptr_t)index;
    free(pointer);
  }
  argument->checksum = accumulated;
  return 1;
}

static void *nalloc_thread_local_worker(void *opaque) {
  nalloc_thread_local_argument *const argument =
      (nalloc_thread_local_argument *)opaque;
  nalloc_thread_local_context *const context = argument->context;
  if (!nalloc_wait_for_launch(&argument->prepare)) {
    return NULL;
  }
  const int prepared = nalloc_thread_local_prepare(argument);
  atomic_store_explicit(&argument->ready, prepared != 0 ? 1 : -1,
                        memory_order_release);
  if (prepared == 0) {
    return NULL;
  }
  if (!nalloc_wait_for_launch(&context->launch)) {
    return NULL;
  }
  if (!nalloc_local_fifo(context->config, context->config->warmup_rounds,
                         &argument->checksum)) {
    atomic_store_explicit(&context->failed, 1, memory_order_release);
  }
  (void)nalloc_barrier_wait(&context->barrier);
  (void)nalloc_barrier_wait(&context->barrier);
  if (atomic_load_explicit(&context->failed, memory_order_acquire) == 0 &&
      !nalloc_local_fifo(context->config, context->config->rounds,
                         &argument->checksum)) {
    atomic_store_explicit(&context->failed, 1, memory_order_release);
  }
  (void)nalloc_barrier_wait(&context->barrier);
  (void)nalloc_barrier_wait(&context->barrier);
  return NULL;
}

static int nalloc_execute_thread_local(const nalloc_workload_config *config,
                                       nalloc_workload_result *result) {
  nalloc_thread_local_context context = {.config = config};
  atomic_init(&context.launch, 0);
  atomic_init(&context.failed, 0);
  if (!atomic_is_lock_free(&context.launch) ||
      !atomic_is_lock_free(&context.failed)) {
    return 0;
  }
  if (pthread_barrier_init(&context.barrier, NULL,
                           (unsigned)config->threads + 1U) != 0) {
    return 0;
  }

  pthread_t threads[NALLOC_PRELOAD_THREAD_COUNT_MAX];
  nalloc_thread_local_argument arguments[NALLOC_PRELOAD_THREAD_COUNT_MAX];
  for (size_t index = 0U; index < config->threads; ++index) {
    arguments[index].context = &context;
    arguments[index].checksum = 0U;
    atomic_init(&arguments[index].prepare, 0);
    atomic_init(&arguments[index].ready, 0);
    if (!atomic_is_lock_free(&arguments[index].prepare) ||
        !atomic_is_lock_free(&arguments[index].ready)) {
      (void)pthread_barrier_destroy(&context.barrier);
      return 0;
    }
  }
  size_t created = 0U;
  for (; created < config->threads; ++created) {
    if (pthread_create(&threads[created], NULL, nalloc_thread_local_worker,
                       &arguments[created]) != 0) {
      break;
    }
  }
  if (created != config->threads) {
    for (size_t index = 0U; index < created; ++index) {
      atomic_store_explicit(&arguments[index].prepare, -1,
                            memory_order_release);
      (void)pthread_join(threads[index], NULL);
    }
    (void)pthread_barrier_destroy(&context.barrier);
    return 0;
  }

  result->rss_initial_kib = nalloc_current_rss_kib(config->page_size);
  int prepared = 1;
  for (size_t index = 0U; index < config->threads; ++index) {
    atomic_store_explicit(&arguments[index].prepare, prepared != 0 ? 1 : -1,
                          memory_order_release);
    if (prepared != 0 && !nalloc_wait_for_launch(&arguments[index].ready)) {
      prepared = 0;
    }
  }
  if (prepared == 0) {
    atomic_store_explicit(&context.launch, -1, memory_order_release);
    for (size_t index = 0U; index < config->threads; ++index) {
      (void)pthread_join(threads[index], NULL);
    }
    (void)pthread_barrier_destroy(&context.barrier);
    return 0;
  }
  atomic_store_explicit(&context.launch, 1, memory_order_release);
  if (!nalloc_barrier_wait(&context.barrier)) {
    atomic_store_explicit(&context.failed, 1, memory_order_release);
  }
  nalloc_metric_snapshot before;
  nalloc_metric_snapshot after;
  struct timespec begin = {0};
  struct timespec end = {0};
  const int started =
      atomic_load_explicit(&context.failed, memory_order_acquire) == 0 &&
      nalloc_metric_snapshot_read_before(config->page_size, &before) &&
      clock_gettime(CLOCK_MONOTONIC, &begin) == 0;
  if (!nalloc_barrier_wait(&context.barrier) ||
      !nalloc_barrier_wait(&context.barrier)) {
    atomic_store_explicit(&context.failed, 1, memory_order_release);
  }
  const int finished =
      started != 0 && clock_gettime(CLOCK_MONOTONIC, &end) == 0 &&
      nalloc_metric_snapshot_read_after(config->page_size, &after);
  if (!nalloc_barrier_wait(&context.barrier)) {
    atomic_store_explicit(&context.failed, 1, memory_order_release);
  }
  for (size_t index = 0U; index < config->threads; ++index) {
    (void)pthread_join(threads[index], NULL);
    result->checksum ^= arguments[index].checksum;
  }
  (void)pthread_barrier_destroy(&context.barrier);
  if (finished == 0 ||
      atomic_load_explicit(&context.failed, memory_order_acquire) != 0) {
    return 0;
  }
  result->elapsed_ns = nalloc_elapsed_ns(begin, end);
  result->pairs =
      config->rounds * (uint64_t)config->batch * (uint64_t)config->threads;
  nalloc_record_metrics(&before, &after, result);
  result->rss_after_cleanup_kib = nalloc_current_rss_kib(config->page_size);
  return 1;
}

static int nalloc_execute(const nalloc_workload_config *config,
                          nalloc_workload_result *result) {
  switch (config->kind) {
  case NALLOC_WORKLOAD_LOCAL_FIFO:
    return nalloc_execute_local(config, nalloc_local_fifo, result);
  case NALLOC_WORKLOAD_LOCAL_LIFO:
    return nalloc_execute_local(config, nalloc_local_lifo, result);
  case NALLOC_WORKLOAD_LOCAL_FIFO_TOUCH:
    return nalloc_execute_local(config, nalloc_local_fifo_touch, result);
  case NALLOC_WORKLOAD_LOCAL_LIFO_TOUCH:
    return nalloc_execute_local(config, nalloc_local_lifo_touch, result);
  case NALLOC_WORKLOAD_PHASE_CHANGE_TOUCH:
    return nalloc_execute_local_phases(
        config,
        (nalloc_local_phases){nalloc_phase_change_warmup,
                              nalloc_local_fifo_touch},
        result);
  case NALLOC_WORKLOAD_PHASE_CYCLE_TOUCH:
    return nalloc_execute_phase_cycle(config, result);
  case NALLOC_WORKLOAD_REMOTE_FREE:
    return nalloc_execute_remote(config, result);
  case NALLOC_WORKLOAD_THREAD_LOCAL:
    return nalloc_execute_thread_local(config, result);
  case NALLOC_WORKLOAD_MIXED_LIFETIME:
    return nalloc_execute_mixed_lifetime(config, result);
  }
  return 0;
}

int main(int argc, char **argv) {
  nalloc_workload_config config;
  const int parsed = nalloc_parse_arguments(argc, argv, &config);
  if (parsed == 2) {
    return 0;
  }
  if (parsed == 0) {
    nalloc_usage(argv[0]);
    return 1;
  }
  if (!nalloc_prepare_purge()) {
    return 1;
  }

  nalloc_workload_result result = {0};
  if (!nalloc_execute(&config, &result) || result.pairs == 0U) {
    (void)fprintf(stderr,
                  "workload failed: purge_steps=%" PRIu32
                  " purge_status=%d errno=%d\n",
                  result.purge_steps, result.purge_status, errno);
    return 2;
  }
  nalloc_preload_benchmark_sink = result.checksum;
  size_t minimum_size = config.sizes[0];
  size_t maximum_size = config.sizes[0];
  for (size_t index = 1U; index < config.size_count; ++index) {
    if (config.sizes[index] < minimum_size) {
      minimum_size = config.sizes[index];
    }
    if (config.sizes[index] > maximum_size) {
      maximum_size = config.sizes[index];
    }
  }
  const double nanoseconds_per_pair =
      (double)result.elapsed_ns / (double)result.pairs;
  (void)printf(
      "workload=%s size_count=%zu size_min=%zu size_max=%zu batch=%zu "
      "threads=%zu rounds=%" PRIu64 " warmup_rounds=%" PRIu64
      " live_bytes=%" PRIu64 " pairs=%" PRIu64 " elapsed_ns=%" PRIu64
      " ns_per_pair=%.3f minor_faults=%" PRIu64 " major_faults=%" PRIu64
      " rss_initial_kib=%" PRIu64 " rss_before_timed_kib=%" PRIu64
      " rss_after_timed_kib=%" PRIu64 " rss_after_cleanup_kib=%" PRIu64
      " max_rss_kib=%" PRIu64 " purge_before_ns=%" PRIu64
      " purge_total_ns=%" PRIu64 " purge_steps=%" PRIu32
      " purge_status=%d checksum=%" PRIuPTR "\n",
      nalloc_workload_name(config.kind), config.size_count, minimum_size,
      maximum_size, config.batch, config.threads, config.rounds,
      config.warmup_rounds, config.live_bytes, result.pairs, result.elapsed_ns,
      nanoseconds_per_pair, result.minor_faults, result.major_faults,
      result.rss_initial_kib, result.rss_before_timed_kib,
      result.rss_after_timed_kib, result.rss_after_cleanup_kib,
      result.max_rss_kib, result.purge_before_ns, result.purge_total_ns,
      result.purge_steps, result.purge_status, result.checksum);
  return 0;
}
