#include "heap_workload.h"
#include "heap.h"
#include <stdlib.h>
#include <string.h>

struct na_heap_work {
  na_heap heap;
  void **items;
  size_t size;
  uint32_t batch, phase;
  int touch;
  enum na_heap_pattern pattern;
  pthread_t worker;
  _Atomic int command;
};

static void release_batch(na_heap_work *work) {
  for (uint32_t i = 0; i < work->batch; ++i) {
    na_heap_free(&work->heap, work->items[i]);
    work->items[i] = NULL;
  }
}

static void *consumer(void *argument) {
  na_heap_work *work = argument;
  for (;;) {
    int command = atomic_load_explicit(&work->command, memory_order_acquire);
    if (command == 2) {
      return NULL;
    }
    if (command == 1) {
      release_batch(work);
      atomic_store_explicit(&work->command, 0, memory_order_release);
    }
  }
}

na_heap_work *na_heap_work_create(enum na_heap_pattern pattern, size_t size,
                                  uint32_t batch, int touch) {
  na_heap_work *work = calloc(1, sizeof(*work));
  if (work == NULL) {
    return NULL;
  }
  work->items = calloc(batch, sizeof(*work->items));
  if (work->items == NULL || !na_heap_init(&work->heap, false)) {
    free(work->items);
    free(work);
    return NULL;
  }
  work->pattern = pattern;
  work->size = size;
  work->batch = batch;
  work->touch = touch;
  atomic_init(&work->command, 0);
  if (pattern == NA_HEAP_REMOTE &&
      pthread_create(&work->worker, NULL, consumer, work) != 0) {
    (void)na_heap_destroy(&work->heap);
    free(work->items);
    free(work);
    return NULL;
  }
  return work;
}

int na_heap_work_run(na_heap_work *work) {
  static const size_t sizes[] = {16, 80, 176, 2048, 2176, 8193, 65537};
  for (uint32_t i = 0; i < work->batch; ++i) {
    size_t size = work->pattern == NA_HEAP_MIXED   ? sizes[i % 7U]
                  : work->pattern == NA_HEAP_PHASE ? sizes[work->phase % 7U]
                                                   : work->size;
    unsigned char *pointer = na_heap_alloc(&work->heap, size);
    work->items[i] = pointer;
    if (pointer == NULL) {
      release_batch(work);
      return 0;
    }
    if (work->touch != 0) {
      for (size_t offset = 0; offset < size; offset += work->heap.pool.page) {
        pointer[offset] = 91;
      }
      pointer[size - 1U] = 93;
    }
  }
  if (work->pattern == NA_HEAP_REMOTE) {
    atomic_store_explicit(&work->command, 1, memory_order_release);
    while (atomic_load_explicit(&work->command, memory_order_acquire) != 0) {
    }
  } else {
    release_batch(work);
  }
  if (work->pattern == NA_HEAP_COLLECT) {
    na_heap_collect(&work->heap);
  }
  ++work->phase;
  return work->pattern != NA_HEAP_DETACH || na_heap_detach(&work->heap);
}

uint32_t na_heap_work_roots(const na_heap_work *work) {
  uint32_t count = 0;
  for (na_root *root = atomic_load(&work->heap.pool.roots); root != NULL;
       root = root->next) {
    ++count;
  }
  return count;
}

void na_heap_work_destroy(na_heap_work *work) {
  if (work->pattern == NA_HEAP_REMOTE) {
    atomic_store_explicit(&work->command, 2, memory_order_release);
    (void)pthread_join(work->worker, NULL);
  }
  if (!na_heap_detach(&work->heap) || !na_heap_destroy(&work->heap)) {
    abort();
  }
  free(work->items);
  free(work);
}

void na_heap_work_retain(na_heap_work *work, size_t bytes) {
  na_heap_retain(&work->heap, bytes);
}
size_t na_heap_work_cached(const na_heap_work *work) {
  return atomic_load(&work->heap.pool.retained) * work->heap.pool.page;
}

int na_heap_work_api(na_heap_work *work, enum na_heap_operation operation,
                     size_t argument) {
  for (uint32_t i = 0; i < work->batch; ++i) {
    void *pointer =
        operation == NA_HEAP_CALLOC ? na_heap_calloc(&work->heap, 1, work->size)
        : operation == NA_HEAP_ALIGNED
            ? na_heap_aligned_alloc(&work->heap, argument, work->size)
            : na_heap_alloc(&work->heap, work->size);
    work->items[i] = pointer;
    if (pointer != NULL && work->touch != 0) {
      memset(pointer, 91, work->size);
    }
    if (pointer != NULL && operation == NA_HEAP_REALLOC) {
      pointer = na_heap_realloc(&work->heap, pointer, argument);
      if (pointer != NULL) {
        work->items[i] = pointer;
      }
    }
    if (pointer == NULL) {
      release_batch(work);
      return 0;
    }
  }
  release_batch(work);
  return 1;
}
