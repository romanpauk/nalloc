#include "support.h"

#include <errno.h>
#include <pthread.h>
#include <string.h>

enum { NORMAL, BEFORE_PUBLISH, AFTER_PUBLISH, AFTER_CLAIM, WAITING };
static _Atomic int mode;
static _Atomic bool entered, proceed, stop;
enum { CONTESTANTS = 4, SPANS = 256 };
static _Atomic unsigned seen[SPANS];

extern "C" void __real_na_block_abandon(na_block *);
extern "C" na_block *__real_na_block_adopt(na_pool *);

static void pause_at(int point) {
  if (atomic_compare_exchange_strong(&mode, &point, WAITING)) {
    atomic_store(&entered, true);
    while (!atomic_load(&proceed)) {
    }
  }
}

extern "C" void __wrap_na_block_abandon(na_block *block) {
  pause_at(BEFORE_PUBLISH);
  __real_na_block_abandon(block);
  pause_at(AFTER_PUBLISH); /* Do not dereference the published descriptor. */
}

extern "C" na_block *__wrap_na_block_adopt(na_pool *pool) {
  na_block *block = __real_na_block_adopt(pool);
  if (block != nullptr) {
    pause_at(AFTER_CLAIM);
  }
  return block;
}

static void pause_setup(int point) {
  atomic_store(&entered, false);
  atomic_store(&proceed, false);
  atomic_store(&mode, point);
}

static void empty(na_pool *pool) {
  EXPECT_EQ(na_block_adopt(pool), nullptr);
  EXPECT_EQ(atomic_load(&pool->abandoned), 0U);
  for (na_root *root = atomic_load(&pool->roots); root != nullptr;
       root = root->next) {
    EXPECT_EQ(atomic_load(&root->refs), 0);
    for (uint32_t word = 0; word < root->capacity / 64U; ++word) {
      EXPECT_EQ(atomic_load(&root->used[word]), 0);
      EXPECT_EQ(atomic_load(&na_abandoned(root)[word]), 0);
    }
    for (uint32_t page = 0; page < root->capacity; ++page) {
      EXPECT_EQ(atomic_load(&root->route[page]), nullptr);
    }
  }
  EXPECT_TRUE(na_pages_destroy(pool));
}

class Owner : public testing::Test {
protected:
  void SetUp() override {
    atomic_store(&mode, NORMAL);
    atomic_store(&entered, false);
    atomic_store(&proceed, false);
    atomic_store(&stop, false);
    for (auto &value : seen) {
      atomic_store(&value, 0);
    }
  }
};

TEST_F(Owner, Geometry) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_owner owner = {&pool, {}};
  EXPECT_EQ(na_owner_adopt(&owner), nullptr);
  EXPECT_EQ(na_owner_open(&owner, 1, (uint32_t)pool.page + 1U, false, 1),
            nullptr);
  EXPECT_TRUE(errno == EINVAL && owner.blocks == nullptr);
  EXPECT_TRUE(atomic_load(&pool.roots) == nullptr &&
              atomic_load(&pool.index) == nullptr);
  uint32_t strides[] = {
      16, 20, 28, 128, 7U * (uint32_t)pool.page / 8U, (uint32_t)pool.page};
  uint32_t pages[] = {1, 3, 16, 65};
  for (size_t i = 0; i < sizeof(strides) / sizeof(strides[0]); ++i) {
    for (size_t j = 0; j < sizeof(pages) / sizeof(pages[0]); ++j) {
      na_block *block = na_owner_open(&owner, pages[j], strides[i], false, 1);
      ASSERT_NE(block, nullptr);
      unsigned char *pointer =
          static_cast<unsigned char *>(na_block_take(block, 1, 1));
      ASSERT_NE(pointer, nullptr);
      memset(pointer, 91, strides[i]);
      na_owner_collect(&owner);
      EXPECT_TRUE(owner.blocks == block && !na_block_empty(block));
      EXPECT_TRUE(pointer[0] == 91 && pointer[strides[i] - 1U] == 91);
      na_block_post(&pool, pointer);
      na_owner_collect(&owner);
      EXPECT_EQ(owner.blocks, nullptr);
    }
  }
  na_block *variable = na_owner_open(&owner, 16, 128, true, 1);
  ASSERT_NE(variable, nullptr);
  void *pointer = static_cast<unsigned char *>(na_block_take(variable, 17, 1));
  ASSERT_NE(pointer, nullptr);
  na_block_post(&pool, pointer);
  na_owner_exit(&owner);
  EXPECT_EQ(owner.blocks, nullptr);
  na_owner_exit(&owner); /* A drained record can be reused or exited again. */
  empty(&pool);
}

typedef struct {
  na_pool *pool;
  unsigned char *pointer[3];
} job;

static void cleanup(void *argument) {
  na_owner_exit(static_cast<na_owner *>(argument));
}

static void prepare(na_owner *owner, job *work) {
  for (unsigned i = 0; i < 3; ++i) {
    uint32_t pages = i == 0 ? 1U : (i == 1 ? 16U : 65U);
    uint32_t stride =
        i == 0 ? 16U : (i == 1 ? 128U : (uint32_t)work->pool->page);
    na_block *block = na_owner_open(owner, pages, stride, i != 0, 1);
    ASSERT_NE(block, nullptr);
    work->pointer[i] = static_cast<unsigned char *>(
        na_block_take(block, i == 0 ? 1U : 17U, 1));
    ASSERT_NE(work->pointer[i], nullptr);
    work->pointer[i][0] = (unsigned char)(73U + i);
  }
  ASSERT_NE(na_owner_open(owner, 1, 32, false, 1),
            nullptr); /* Empty at exit. */
}

static void exit_work(void *argument) {
  job *work = static_cast<job *>(argument);
  na_owner owner = {work->pool, {}};
  pthread_cleanup_push(cleanup, &owner);
  prepare(&owner, work);
  pthread_exit(
      nullptr); /* Runs the explicit cleanup before stack lifetime ends. */
  pthread_cleanup_pop(1);
  return;
}

TEST_F(Owner, ThreadExit) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  job work = {&pool, {}};
  pthread_t thread;
  EXPECT_EQ(pthread_create(&thread, nullptr, run_thread<exit_work>, &work), 0);
  EXPECT_EQ(pthread_join(thread, nullptr), 0);
  EXPECT_TRUE(!na_pages_destroy(&pool) && errno == EBUSY);
  (void)na_pages_trim(&pool);
  for (unsigned i = 0; i < 3; ++i) {
    EXPECT_EQ(work.pointer[i][0], 73U + i);
  }
  na_block_post(&pool,
                work.pointer[0]); /* Return after the owner has exited. */
  na_owner owner = {&pool, {}};
  unsigned adopted = 0;
  while (na_owner_adopt(&owner) != nullptr) {
    ++adopted;
  }
  EXPECT_EQ(adopted, 3);
  na_block_post(&pool, work.pointer[1]);
  na_block_post(&pool, work.pointer[2]);
  na_owner_collect(&owner);
  EXPECT_EQ(owner.blocks, nullptr);
  empty(&pool);
}

TEST_F(Owner, Publication) {
  for (int point = BEFORE_PUBLISH; point <= AFTER_PUBLISH; ++point) {
    na_pool pool;
    ASSERT_TRUE(na_pages_init(&pool, false));
    job work = {&pool, {}};
    pause_setup(point);
    pthread_t thread;
    EXPECT_EQ(pthread_create(&thread, nullptr, run_thread<exit_work>, &work),
              0);
    while (!atomic_load(&entered)) {
    }
    EXPECT_EQ(atomic_load(&pool.abandoned), point == BEFORE_PUBLISH ? 0U : 1U);
    na_owner peer = {&pool, {}};
    na_block *claimed = na_owner_adopt(&peer);
    EXPECT_EQ(atomic_load(&pool.abandoned), 0U);
    if (point == BEFORE_PUBLISH) {
      EXPECT_EQ(claimed, nullptr);
    } else {
      ASSERT_TRUE(claimed != nullptr && claimed->data == work.pointer[2]);
      na_block_post(&pool, work.pointer[2]);
      na_owner_collect(&peer);
      EXPECT_EQ(peer.blocks, nullptr);
    }
    na_block *fresh = na_owner_open(&peer, 1, 16, false, 1);
    ASSERT_NE(fresh, nullptr);
    unsigned char *pointer =
        static_cast<unsigned char *>(na_block_take(fresh, 1, 1));
    ASSERT_NE(pointer, nullptr);
    if (point == AFTER_PUBLISH) {
      EXPECT_EQ(pointer,
                work.pointer[2]); /* Reuse before former exit resumes. */
    }
    memset(pointer, 42, 16);
    atomic_store(&proceed, true);
    EXPECT_EQ(pthread_join(thread, nullptr), 0);
    EXPECT_EQ(atomic_load(&pool.abandoned), point == BEFORE_PUBLISH ? 3U : 2U);
    EXPECT_TRUE(pointer[0] == 42 && !na_block_empty(fresh));
    na_block_give(fresh, pointer);
    for (unsigned i = 0; i < (point == BEFORE_PUBLISH ? 3U : 2U); ++i) {
      EXPECT_EQ(work.pointer[i][0], 73U + i);
      na_block_post(&pool, work.pointer[i]);
    }
    while (na_owner_adopt(&peer) != nullptr) {
    }
    na_owner_exit(&peer);
    atomic_store(&mode, NORMAL);
    empty(&pool);
  }
}

static void adopt_work(void *argument) {
  na_owner owner = {static_cast<na_pool *>(argument), {}};
  ASSERT_NE(na_owner_adopt(&owner), nullptr);
  na_owner_exit(&owner);
  return;
}

TEST_F(Owner, Claimed) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_owner owner = {&pool, {}};
  na_block *block = na_owner_open(&owner, 1, 16, false, 1);
  ASSERT_NE(block, nullptr);
  unsigned char *pointer =
      static_cast<unsigned char *>(na_block_take(block, 1, 1));
  ASSERT_NE(pointer, nullptr);
  memset(pointer, 91, 16);
  na_owner_exit(&owner);
  pause_setup(AFTER_CLAIM);
  pthread_t thread;
  EXPECT_EQ(pthread_create(&thread, nullptr, run_thread<adopt_work>, &pool), 0);
  while (!atomic_load(&entered)) {
  }
  EXPECT_EQ(na_owner_adopt(&owner), nullptr);
  (void)na_pages_trim(&pool);
  EXPECT_TRUE(pointer[0] == 91 && pointer[15] == 91);
  na_block *peer = na_owner_open(&owner, 1, 32, false, 1);
  ASSERT_TRUE(peer != nullptr && peer->data != pointer);
  na_block_post(&pool, pointer);
  atomic_store(&proceed, true);
  EXPECT_EQ(pthread_join(thread, nullptr), 0);
  na_owner_exit(&owner);
  atomic_store(&mode, NORMAL);
  empty(&pool);
}

static void contest_work(void *argument) {
  na_owner owner = {static_cast<na_pool *>(argument), {}};
  na_block *block;
  while ((block = na_owner_adopt(&owner)) != nullptr) {
    unsigned id;
    memcpy(&id, block->data, sizeof(id));
    EXPECT_TRUE(id < SPANS && atomic_fetch_add(&seen[id], 1) == 0);
    na_block_give(block, block->data);
    na_owner_collect(&owner);
  }
  EXPECT_EQ(owner.blocks, nullptr);
  return;
}

TEST_F(Owner, Contention) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_owner owner = {&pool, {}};
  for (unsigned i = 0; i < SPANS; ++i) {
    na_block *block = na_owner_open(&owner, 1, 16, false, 1);
    ASSERT_NE(block, nullptr);
    void *pointer = static_cast<unsigned char *>(na_block_take(block, 1, 1));
    ASSERT_NE(pointer, nullptr);
    memcpy(pointer, &i, sizeof(i));
  }
  na_owner_exit(&owner);
  pthread_t threads[CONTESTANTS];
  for (unsigned i = 0; i < CONTESTANTS; ++i) {
    EXPECT_EQ(
        pthread_create(&threads[i], nullptr, run_thread<contest_work>, &pool),
        0);
  }
  for (unsigned i = 0; i < CONTESTANTS; ++i) {
    EXPECT_EQ(pthread_join(threads[i], nullptr), 0);
  }
  for (unsigned i = 0; i < SPANS; ++i) {
    EXPECT_EQ(atomic_load(&seen[i]), 1);
  }
  empty(&pool);
}

static void churn_work(void *argument) {
  na_owner owner = {static_cast<na_pool *>(argument), {}};
  for (unsigned trial = 0; trial < 2000; ++trial) {
    bool variable = trial % 2U != 0;
    na_block *block = na_owner_open(&owner, variable ? 16U : 1U,
                                    variable ? 128U : 16U, variable, 1);
    ASSERT_NE(block, nullptr);
    size_t bytes = variable ? 17U * 128U : 16U;
    unsigned char *pointer = static_cast<unsigned char *>(
        na_block_take(block, variable ? 17U : 1U, 1));
    ASSERT_NE(pointer, nullptr);
    memset(pointer, 91, bytes);
    na_owner_exit(&owner);
    EXPECT_TRUE(pointer[0] == 91 && pointer[bytes - 1U] == 91);
    na_block_post(owner.pool, pointer);
    block = na_owner_adopt(&owner);
    if (block != nullptr) {
      pointer = static_cast<unsigned char *>(na_block_take(block, 1, 1));
      ASSERT_NE(pointer, nullptr);
      memset(pointer, 42, block->stride);
      na_block_give(block, pointer);
    }
    na_owner_exit(&owner);
  }
  return;
}

static void trim_work(void *argument) {
  while (!atomic_load(&stop)) {
    (void)na_pages_trim(static_cast<na_pool *>(argument));
  }
  return;
}

TEST_F(Owner, ConcurrentTrim) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  pthread_t threads[CONTESTANTS], trimmer;
  EXPECT_EQ(pthread_create(&trimmer, nullptr, run_thread<trim_work>, &pool), 0);
  for (unsigned i = 0; i < CONTESTANTS; ++i) {
    EXPECT_EQ(
        pthread_create(&threads[i], nullptr, run_thread<churn_work>, &pool), 0);
  }
  for (unsigned i = 0; i < CONTESTANTS; ++i) {
    EXPECT_EQ(pthread_join(threads[i], nullptr), 0);
  }
  atomic_store(&stop, true);
  EXPECT_EQ(pthread_join(trimmer, nullptr), 0);
  na_owner owner = {&pool, {}};
  while (na_owner_adopt(&owner) != nullptr) {
    na_owner_collect(&owner);
    EXPECT_EQ(owner.blocks, nullptr);
  }
  empty(&pool);
}
