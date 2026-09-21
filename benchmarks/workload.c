#include "workload.h"

#include "range.h"

#include <pthread.h>
#include <stdlib.h>

enum { LIMIT = 4096, WORDS = LIMIT / 64 };

/* Keep the handoff flag and remote-return words off owner-written lines. */
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding)
struct na_workload {
  na_span span;
  _Alignas(64) uint64_t used[WORDS];
  _Alignas(64) _Atomic uint64_t returned[WORDS];
  uint32_t length[LIMIT];
  uint32_t starts[LIMIT];
  uint32_t count, batch, alignment;
  enum na_pattern pattern;
  pthread_t thread;
  _Alignas(64) _Atomic unsigned job;
};

static void *return_batch(void *argument) {
  na_workload *work = argument;
  for (;;) {
    unsigned job = atomic_load_explicit(&work->job, memory_order_acquire);
    if (job == 2) {
      return NULL;
    }
    if (job == 1) {
      for (uint32_t i = 0; i < work->batch; ++i) {
        na_post(&work->span, work->starts[i]);
      }
      atomic_store_explicit(&work->job, 0, memory_order_release);
    }
  }
}

static int populate(na_workload *work) {
  uint32_t count = work->pattern == NA_SPARSE ? 1U : 8U;
  uint32_t limit = work->span.capacity;
  if (work->pattern == NA_SPARSE) {
    limit -= work->batch;
  }
  for (uint32_t i = 0; i < limit; i += count) {
    if (na_take(&work->span, work->used, count, 1, 0) != i) {
      return 0;
    }
  }
  if (work->pattern != NA_SPARSE) {
    uint32_t period = work->pattern == NA_MIXED ? 4U : 2U;
    for (uint32_t i = 0; i < limit; i += count) {
      if ((i / count) % period != 0) {
        na_give(&work->span, work->used, i);
      }
    }
  }
  return 1;
}

na_workload *na_workload_create(enum na_pattern pattern, uint32_t capacity,
                                uint32_t count, uint32_t batch,
                                uint32_t alignment) {
  if (capacity == 0 || capacity > LIMIT || batch == 0 || batch > capacity) {
    return NULL;
  }
  /* Test storage only: neither allocation nor initialization is timed. */
  na_workload *work = aligned_alloc(64, sizeof(*work));
  if (work == NULL) {
    return NULL;
  }
  *work = (na_workload){0};
  work->span = (na_span){.returned = work->returned,
                         .length = count == 1 ? NULL : work->length,
                         .capacity = capacity};
  na_span_init(&work->span, work->used);
  work->count = count;
  work->batch = batch;
  work->alignment = alignment;
  work->pattern = pattern;
  atomic_init(&work->job, 0);
  for (unsigned i = 0; i < WORDS; ++i) {
    atomic_init(&work->returned[i], 0);
  }
  if (!atomic_is_lock_free(work->returned)) {
    free(work);
    return NULL;
  }
  if ((pattern == NA_SPARSE || pattern == NA_MIXED || pattern == NA_MISS) &&
      !populate(work)) {
    free(work);
    return NULL;
  }
  if (pattern == NA_REMOTE &&
      pthread_create(&work->thread, NULL, return_batch, work) != 0) {
    free(work);
    return NULL;
  }
  return work;
}

int na_workload_run(na_workload *work) {
  if (work->pattern == NA_MISS) {
    for (uint32_t i = 0; i < work->batch; ++i) {
      if (na_take(&work->span, work->used, work->count, work->alignment, 0) !=
          work->span.capacity) {
        return 0;
      }
    }
    return 1;
  }
  for (uint32_t i = 0; i < work->batch; ++i) {
    uint32_t count =
        work->pattern == NA_MIXED ? 4U * (1U + i % 3U) : work->count;
    work->starts[i] =
        na_take(&work->span, work->used, count, work->alignment, 0);
    if (work->starts[i] == work->span.capacity) {
      return 0;
    }
  }
  if (work->pattern == NA_REMOTE) {
    atomic_store_explicit(&work->job, 1, memory_order_release);
    while (atomic_load_explicit(&work->job, memory_order_acquire) != 0) {
    }
    return na_collect(&work->span, work->used) == work->batch;
  }
  for (uint32_t i = 0; i < work->batch; ++i) {
    na_give(&work->span, work->used, work->starts[i]);
  }
  return 1;
}

void na_workload_destroy(na_workload *work) {
  if (work->pattern == NA_REMOTE) {
    atomic_store_explicit(&work->job, 2, memory_order_release);
    if (pthread_join(work->thread, NULL) != 0) {
      abort();
    }
  }
  free(work);
}

uint32_t na_workload_metadata(const na_workload *work) {
  /* Active span storage, excluding the harness and cache-line padding. */
  return (uint32_t)sizeof(na_span) + 16U * ((work->span.capacity + 63U) / 64U) +
         (work->span.length == NULL ? 0U : 4U * work->span.capacity);
}
