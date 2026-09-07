#include "block.h"
#include "check.h"
#include "index.h"
#include "vm.h"

#include <errno.h>
#include <pthread.h>
#include <string.h>

enum { NORMAL, BEFORE_POST, AFTER_POST, INDEX_RACE, WAITING };
static _Atomic int mode;
static _Atomic bool entered, proceed;

void __real_na_post(const na_span *, uint32_t);
void *__real_na_vm_map(size_t, size_t, size_t, bool);

static void pause_at(int point) {
  if (atomic_compare_exchange_strong(&mode, &point, WAITING)) {
    atomic_store(&entered, true);
    while (!atomic_load(&proceed)) {
    }
  }
}

void __wrap_na_post(const na_span *span, uint32_t first) {
  pause_at(BEFORE_POST);
  __real_na_post(span, first);
  pause_at(AFTER_POST); /* Deliberately no later access to span. */
}

void *__wrap_na_vm_map(size_t bytes, size_t alignment, size_t page, bool huge) {
  void *result = __real_na_vm_map(bytes, alignment, page, huge);
  if (bytes == page) {
    pause_at(INDEX_RACE);
  }
  return result;
}

static void geometry(void) {
  na_pool pool;
  CHECK(na_pages_init(&pool, false));
  CHECK(na_block_open(&pool, 0, 16, false) == NULL && errno == EINVAL);
  CHECK(na_block_open(&pool, 1, 0, false) == NULL && errno == EINVAL);
  CHECK(na_block_open(&pool, 1, 16, true) == NULL && errno == EINVAL);
  CHECK(na_block_open(&pool, UINT32_MAX, 16, false) == NULL && errno == EINVAL);
  CHECK(atomic_load(&pool.roots) == NULL && atomic_load(&pool.index) == NULL);
  na_block *medium = na_block_open(&pool, 16, 128, true);
  CHECK(medium != NULL && medium->live == 0);
  na_root *root = medium->pages.root;
  unsigned char *base = medium->data;
  CHECK((uintptr_t)medium % 64U == 0);
  CHECK((uintptr_t)medium->span.used % 64U == 0);
  CHECK((uintptr_t)medium->span.returned % 64U == 0);
  memset(medium->span.length, 0xA5,
         (size_t)medium->span.capacity * sizeof(uint32_t));
  unsigned char *a = na_block_take(medium, 17, 4);
  unsigned char *b = na_block_take(medium, 70, 1);
  CHECK(a == base && b == base + 17U * 128U);
  for (uint32_t i = 0; i < medium->span.capacity; ++i) {
    CHECK(medium->span.length[i] == (i == 0    ? 17U
                                     : i == 17 ? 70U
                                               : UINT32_C(0xA5A5A5A5)));
  }
  memset(a, 91, 17U * 128U);
  memset(b, 73, 70U * 128U);
  CHECK(na_block_find(&pool, a) == medium);
  CHECK(na_block_find(&pool, b + 70U * 128U - 1U) == medium);
  CHECK(!na_block_close(medium) && errno == EBUSY);
  CHECK(!na_pages_destroy(&pool) && errno == EBUSY);
  na_block_post(&pool, b);
  CHECK(medium->live == 2);
  CHECK(na_block_collect(medium) == 1 && medium->live == 1);
  CHECK(a[0] == 91 && a[17U * 128U - 1U] == 91);
  na_block_give(medium, a);
  CHECK(na_block_close(medium));
  CHECK(na_block_find(&pool, base) == NULL); /* Quiescent route inspection. */
  na_block *small[16];
  for (unsigned i = 0; i < 16; ++i) {
    small[i] = na_block_open(&pool, 1, 16U * (1U + i % 8U), false);
    CHECK(small[i] != NULL && small[i]->pages.root == root);
    CHECK(small[i]->data == base + (size_t)i * pool.page);
    void *pointer = na_block_take(small[i], 1, 1);
    CHECK(pointer != NULL && na_block_find(&pool, pointer) == small[i]);
    na_block_post(&pool, pointer);
  }
  for (unsigned i = 0; i < 16; ++i) {
    CHECK(na_block_close(small[i])); /* Drains its final remote return. */
  }
  medium = na_block_open(&pool, 16, 128, true);
  CHECK(medium != NULL && medium->data == base && medium->span.hint == 0);
  a = na_block_take(medium, medium->span.capacity, 1);
  CHECK(a == base && na_block_take(medium, 1, 1) == NULL);
  CHECK(na_block_find(&pool, a + (size_t)16 * pool.page - 1U) == medium);
  na_block_post(&pool, a);
  CHECK(na_block_close(medium));
  CHECK(na_pages_destroy(&pool));
}

static void directory(void) {
  na_pool pool;
  CHECK(na_pages_init(&pool, false));
  CHECK(na_root_find(&pool, &pool) == NULL);
  na_pages runs[NA_BUCKETS + 1];
  uint32_t count = (uint32_t)((UINT64_C(1) << NA_ROOT_SHIFT) / pool.page);
  if (count < 64) {
    count = 64;
  }
  for (unsigned i = 0; i < NA_BUCKETS + 1U; ++i) {
    runs[i] = na_pages_take(&pool, count, 1);
    CHECK(runs[i].root != NULL);
  }
  bool collision = false;
  na_index *index = atomic_load(&pool.index);
  for (unsigned key = 0; key < NA_BUCKETS; ++key) {
    na_link *head = atomic_load(&index->buckets[key]);
    collision |= head != NULL && head->next != NULL;
  }
  CHECK(collision);
  for (unsigned i = 0; i < NA_BUCKETS + 1U; ++i) {
    unsigned char *data = na_pages_data(runs[i]);
    CHECK(na_root_find(&pool, data) == runs[i].root);
    CHECK(na_root_find(&pool, data + (size_t)count * pool.page - 1U) ==
          runs[i].root);
    CHECK(na_root_find(&pool, data - 1) == NULL);
    CHECK(na_root_find(&pool, runs[i].root) == NULL);
    CHECK(na_root_find(
              &pool, (void *)((uintptr_t)data ^ (UINT64_C(1) << 60))) == NULL);
    na_pages_give(runs[i]);
  }
  na_pages large = na_pages_take(&pool, 3U * count + 1U, 1);
  CHECK(large.root != NULL);
  for (size_t i = 0; i < na_links_count(large.root); ++i) {
    unsigned char *data = large.root->data + (i << NA_ROOT_SHIFT);
    CHECK(na_root_find(&pool, data) == large.root);
    CHECK(na_root_find(&pool, data + (UINT64_C(1) << NA_ROOT_SHIFT) - 1U) ==
          large.root);
  }
  na_pages_give(large);
  CHECK(na_pages_destroy(&pool));
  CHECK(atomic_load(&pool.index) == NULL && na_root_find(&pool, &pool) == NULL);
}

typedef struct {
  na_pool *pool;
  void *pointer;
  na_block *block;
} job;

static void *post_work(void *argument) {
  job *work = argument;
  na_block_post(work->pool, work->pointer);
  return NULL;
}

static void pause_setup(int point) {
  atomic_store(&entered, false);
  atomic_store(&proceed, false);
  atomic_store(&mode, point);
}

static void lifetime(void) {
  na_pool pool;
  CHECK(na_pages_init(&pool, false));
  for (int point = BEFORE_POST; point <= AFTER_POST; ++point) {
    na_block *block = na_block_open(&pool, 16, 128, true);
    CHECK(block != NULL);
    unsigned char *base = block->data;
    job work = {&pool, na_block_take(block, 17, 1), NULL};
    CHECK(work.pointer != NULL);
    pause_setup(point);
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, post_work, &work) == 0);
    while (!atomic_load(&entered)) {
    }
    if (point == BEFORE_POST) {
      CHECK(!na_block_close(block) && errno == EBUSY);
      atomic_store(&proceed, true);
      CHECK(pthread_join(thread, NULL) == 0);
    }
    CHECK(na_block_close(block));
    na_block *fresh = na_block_open(&pool, 1, 16, false);
    CHECK(fresh != NULL && fresh->data == base);
    unsigned char *pointer = na_block_take(fresh, 1, 1);
    CHECK(pointer != NULL);
    memset(pointer, 42, 16);
    if (point == AFTER_POST) {
      atomic_store(&proceed, true);
      CHECK(pthread_join(thread, NULL) == 0);
    }
    CHECK(pointer[0] == 42 && fresh->live == 1);
    na_block_give(fresh, pointer);
    CHECK(na_block_close(fresh));
    atomic_store(&mode, NORMAL);
  }
  CHECK(na_pages_destroy(&pool));
}

static void *open_work(void *argument) {
  job *work = argument;
  work->block = na_block_open(work->pool, 1, 16, false);
  return NULL;
}

static void index_race(void) {
  na_pool pool;
  CHECK(na_pages_init(&pool, false));
  pause_setup(INDEX_RACE);
  job work = {&pool, NULL, NULL};
  pthread_t thread;
  CHECK(pthread_create(&thread, NULL, open_work, &work) == 0);
  while (!atomic_load(&entered)) {
  }
  na_block *peer = na_block_open(&pool, 1, 32, false);
  CHECK(peer != NULL);
  atomic_store(&proceed, true);
  CHECK(pthread_join(thread, NULL) == 0);
  CHECK(work.block != NULL && work.block->pages.root != peer->pages.root);
  void *a = na_block_take(peer, 1, 1);
  void *b = na_block_take(work.block, 1, 1);
  CHECK(na_block_find(&pool, a) == peer &&
        na_block_find(&pool, b) == work.block);
  na_block_post(&pool, a);
  na_block_post(&pool, b);
  CHECK(na_block_close(peer) && na_block_close(work.block));
  atomic_store(&mode, NORMAL);
  CHECK(na_pages_destroy(&pool));
}

static void *churn_work(void *argument) {
  na_pool *pool = argument;
  for (unsigned trial = 0; trial < 2000; ++trial) {
    bool variable = trial % 2U != 0;
    na_block *block = na_block_open(pool, variable ? 16U : 1U,
                                    variable ? 128U : 16U, variable);
    CHECK(block != NULL);
    uint32_t count = variable ? 17U : 1U;
    unsigned char *pointer = na_block_take(block, count, 1);
    CHECK(pointer != NULL && na_block_find(pool, pointer) == block);
    memset(pointer, 91, (size_t)count * block->stride);
    CHECK(pointer[0] == 91 &&
          pointer[(size_t)count * block->stride - 1U] == 91);
    na_block_post(pool, pointer);
    CHECK(na_block_close(block));
  }
  return NULL;
}

static _Atomic bool stop;
static void *trim_work(void *argument) {
  while (!atomic_load(&stop)) {
    (void)na_pages_trim(argument);
  }
  return NULL;
}

static void concurrent(void) {
  na_pool pool;
  CHECK(na_pages_init(&pool, false));
  pthread_t threads[4];
  pthread_t trimmer;
  CHECK(pthread_create(&trimmer, NULL, trim_work, &pool) == 0);
  for (unsigned i = 0; i < 4; ++i) {
    CHECK(pthread_create(&threads[i], NULL, churn_work, &pool) == 0);
  }
  for (unsigned i = 0; i < 4; ++i) {
    CHECK(pthread_join(threads[i], NULL) == 0);
  }
  atomic_store(&stop, true);
  CHECK(pthread_join(trimmer, NULL) == 0);
  CHECK(na_pages_destroy(&pool));
}

const na_test_case na_tests[] = {{"Geometry", geometry},
                                 {"Directory", directory},
                                 {"Lifetime", lifetime},
                                 {"IndexRace", index_race},
                                 {"ConcurrentTrim", concurrent}};
const size_t na_test_count = sizeof(na_tests) / sizeof(na_tests[0]);
