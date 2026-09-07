#include "block_workload.h"
#include "block.h"
#include "index.h"
#include "owner.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* Queue handoff is deliberately separate from the owner's hot fixture state. */
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding)
struct na_block_work {
  na_pool pool;
  na_block *block;
  pthread_t thread;
  uint32_t pages, stride, count, batch;
  enum na_block_pattern pattern;
  int worker_live;
  na_owner owner;
  _Alignas(64) _Atomic uint32_t job;
  struct {
    na_block *block;
    void *pointer;
  } entries[];
};

static void adopt_work(na_block_work *work, uint32_t count) {
  na_owner owner = {.pool = &work->pool};
  for (uint32_t i = 0; i < count; ++i) {
    na_block *block = na_owner_adopt(&owner);
    if (block == NULL) {
      abort();
    }
    na_block_give(block,
                  block->data); /* One live start per transferred span. */
  }
  na_owner_exit(&owner);
}

static void *return_work(void *argument) {
  na_block_work *work = argument;
  for (;;) {
    uint32_t job = atomic_load_explicit(&work->job, memory_order_acquire);
    if (job == UINT32_MAX) {
      return NULL;
    }
    if (job == 0) {
      continue;
    }
    if (work->pattern == NA_BLOCK_HANDOFF) {
      adopt_work(work, job);
    } else {
      for (uint32_t i = 0; i < job; ++i) {
        na_block_post(&work->pool, work->entries[i].pointer);
      }
    }
    atomic_store_explicit(&work->job, 0, memory_order_release);
  }
}

static void handoff(na_block_work *work, uint32_t count) {
  atomic_store_explicit(&work->job, count, memory_order_release);
  while (atomic_load_explicit(&work->job, memory_order_acquire) != 0) {
  }
}

static int owner_work(na_block_work *work) {
  uint32_t made = 0;
  for (; made < work->batch; ++made) {
    na_block *block = na_owner_open(&work->owner, work->pages, work->stride,
                                    work->pages != 1, 1);
    if (block == NULL || na_block_take(block, work->count, 1) == NULL) {
      break;
    }
  }
  na_owner_exit(&work->owner);
  handoff(work, made);
  return made == work->batch;
}

static int lookup_work(na_block_work *work) {
  for (uint32_t i = 0; i < work->batch; ++i) {
    if (na_block_find(&work->pool, work->entries[i].pointer) !=
        work->entries[i].block) {
      return 0;
    }
  }
  return 1;
}

int na_block_work_run(na_block_work *work) {
  if (work->pattern == NA_BLOCK_HANDOFF) {
    return owner_work(work);
  }
  if (work->pattern == NA_BLOCK_ADOPT) {
    na_block_abandon(work->block);
    work->block = na_block_adopt(&work->pool);
    if (work->block == NULL) {
      return 0;
    }
  }
  if (work->pattern == NA_BLOCK_LOOKUP) {
    return lookup_work(work);
  }
  if (work->pattern == NA_BLOCK_CYCLE) {
    work->block = na_block_open(&work->pool, work->pages, work->stride,
                                work->pages != 1, 1);
    if (work->block == NULL) {
      return 0;
    }
  }
  uint32_t made = 0;
  for (; made < work->batch; ++made) {
    work->entries[made].pointer = na_block_take(work->block, work->count, 1);
    if (work->entries[made].pointer == NULL) {
      break;
    }
  }
  if (work->pattern == NA_BLOCK_REMOTE && made != 0) {
    handoff(work, made);
    if (na_block_collect(work->block) != made) {
      abort();
    }
  } else {
    for (uint32_t i = 0; i < made; ++i) {
      na_block_give(work->block, work->entries[i].pointer);
    }
  }
  if (work->pattern == NA_BLOCK_CYCLE) {
    if (!na_block_close(work->block)) {
      abort();
    }
    work->block = NULL;
  }
  return made == work->batch;
}

na_block_work *na_block_work_create(enum na_block_pattern pattern,
                                    uint32_t pages, uint32_t stride,
                                    uint32_t count, uint32_t batch) {
  size_t bytes = sizeof(na_block_work) +
                 (size_t)batch * sizeof(((na_block_work *)0)->entries[0]);
  na_block_work *work = aligned_alloc(64, (bytes + 63U) & ~(size_t)63U);
  if (work == NULL) {
    return NULL;
  }
  memset(work, 0, bytes);
  if (!na_pages_init(&work->pool, false)) {
    free(work);
    return NULL;
  }
  work->pattern = pattern;
  work->owner.pool = &work->pool;
  work->pages = pages;
  work->stride = stride;
  work->count = count;
  work->batch = batch;
  atomic_init(&work->job, 0);
  if (pattern == NA_BLOCK_LOOKUP) {
    uint32_t root_pages =
        (uint32_t)((UINT64_C(1) << NA_ROOT_SHIFT) / work->pool.page);
    for (uint32_t i = 0; i < batch; ++i) {
      na_block *block =
          na_block_open(&work->pool, root_pages < 64 ? 64 : root_pages,
                        (uint32_t)work->pool.page, false, 1);
      work->entries[i].block = block;
      if (block == NULL) {
        na_block_work_destroy(work);
        return NULL;
      }
      work->entries[i].pointer = na_block_take(block, 1, 1);
    }
  } else {
    work->block = na_block_open(&work->pool, pages, stride, pages != 1, 1);
    if (work->block == NULL) {
      na_block_work_destroy(work);
      return NULL;
    }
    if (pattern == NA_BLOCK_CYCLE || pattern == NA_BLOCK_HANDOFF) {
      (void)na_block_close(work->block);
      work->block = NULL;
    }
  }
  if (pattern == NA_BLOCK_REMOTE || pattern == NA_BLOCK_HANDOFF) {
    work->worker_live =
        pthread_create(&work->thread, NULL, return_work, work) == 0;
    if (!work->worker_live) {
      na_block_work_destroy(work);
      return NULL;
    }
  }
  return work;
}

uint32_t na_block_work_chain(const na_block_work *work) {
  na_index *index = atomic_load(&work->pool.index);
  uint32_t maximum = 0;
  for (unsigned key = 0; key < NA_BUCKETS; ++key) {
    uint32_t count = 0;
    for (na_link *link = atomic_load(&index->buckets[key]); link != NULL;
         link = link->next) {
      ++count;
    }
    if (count > maximum) {
      maximum = count;
    }
  }
  return maximum;
}

void na_block_work_destroy(na_block_work *work) {
  if (work->worker_live) {
    atomic_store_explicit(&work->job, UINT32_MAX, memory_order_release);
    if (pthread_join(work->thread, NULL) != 0) {
      abort();
    }
  }
  for (uint32_t i = 0; i < work->batch; ++i) {
    if (work->entries[i].block != NULL) {
      if (work->entries[i].pointer != NULL) {
        na_block_give(work->entries[i].block, work->entries[i].pointer);
      }
      (void)na_block_close(work->entries[i].block);
    }
  }
  if (work->block != NULL) {
    (void)na_block_close(work->block);
  }
  if (!na_pages_destroy(&work->pool)) {
    abort();
  }
  free(work);
}
