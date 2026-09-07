#include "support.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

/* Link-time wrappers keep fault injection and pause points out of the core. */
enum {
  NORMAL,
  MAP,
  PROTECT,
  ADVISE,
  UNMAP,
  FIND_PAUSE,
  TRIM_PAUSE,
  MAP_PAUSE,
  WAITING
};
static _Atomic int mode;
static _Atomic unsigned calls;
static unsigned fail_at;
static _Atomic bool entered, proceed, stop;
static _Atomic size_t mapped;

extern "C" void *__real_mmap(void *, size_t, int, int, int, off_t);
extern "C" int __real_mprotect(void *, size_t, int);
extern "C" int __real_munmap(void *, size_t);
extern "C" int __real_madvise(void *, size_t, int);
extern "C" uint32_t __real_na_reserve(_Atomic uint64_t *, uint32_t, uint32_t,
                                      uint64_t);

static bool fail(int operation) {
  if (atomic_load(&mode) == operation &&
      atomic_fetch_add(&calls, 1) == fail_at) {
    errno = ENOMEM;
    return true;
  }
  return false;
}

static void pause_at(int operation) {
  if (atomic_compare_exchange_strong(&mode, &operation, WAITING)) {
    atomic_store(&entered, true);
    while (!atomic_load(&proceed)) {
    }
  }
}

extern "C" void *__wrap_mmap(void *address, size_t bytes, int protection,
                             int flags, int fd, off_t offset) {
  if (fail(MAP)) {
    return MAP_FAILED;
  }
  void *result = __real_mmap(address, bytes, protection, flags, fd, offset);
  if (result != MAP_FAILED) {
    atomic_fetch_add(&mapped, bytes);
    pause_at(MAP_PAUSE);
  }
  return result;
}

extern "C" int __wrap_mprotect(void *address, size_t bytes, int protection) {
  return fail(PROTECT) ? -1 : __real_mprotect(address, bytes, protection);
}

extern "C" int __wrap_munmap(void *address, size_t bytes) {
  if (fail(UNMAP)) {
    return -1;
  }
  int result = __real_munmap(address, bytes);
  if (result == 0) {
    EXPECT_GE(atomic_fetch_sub(&mapped, bytes), bytes);
  }
  return result;
}

extern "C" int __wrap_madvise(void *address, size_t bytes, int advice) {
  if (advice == MADV_DONTNEED) {
    pause_at(TRIM_PAUSE);
  }
  return fail(ADVISE) ? -1 : __real_madvise(address, bytes, advice);
}

extern "C" uint32_t __wrap_na_reserve(_Atomic uint64_t *word, uint32_t count,
                                      uint32_t alignment, uint64_t allowed) {
  pause_at(FIND_PAUSE);
  return __real_na_reserve(word, count, alignment, allowed);
}

static void empty(const na_pool *pool) {
  size_t warm = 0;
  for (na_root *root = atomic_load(&pool->roots); root != nullptr;
       root = root->next) {
    EXPECT_EQ(atomic_load(&root->refs), 0);
    for (uint32_t word = 0; word < root->capacity / 64U; ++word) {
      EXPECT_EQ(atomic_load(&root->used[word]), 0);
      warm += (size_t)__builtin_popcountll(atomic_load(&na_warm(root)[word]));
    }
  }
  EXPECT_EQ(atomic_load(&pool->retained), warm);
}

class Pages : public testing::Test {
protected:
  void SetUp() override {
    atomic_store(&mode, NORMAL);
    atomic_store(&entered, false);
    atomic_store(&proceed, false);
    atomic_store(&calls, 0);
    atomic_store(&mapped, 0);
    fail_at = 0;
    atomic_store(&stop, false);
  }
};

TEST_F(Pages, Failures) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  EXPECT_TRUE(na_pages_take(&pool, 0, 1).root == nullptr && errno == EINVAL);
  EXPECT_TRUE(na_pages_take(&pool, UINT32_MAX, 1).root == nullptr &&
              errno == EINVAL);
  EXPECT_TRUE(na_pages_take(&pool, 1, 0).root == nullptr && errno == EINVAL);
  EXPECT_TRUE(na_pages_take(&pool, 1, 3).root == nullptr && errno == EINVAL);
  for (int operation = MAP; operation <= UNMAP; ++operation) {
    for (fail_at = 0; fail_at < 3; ++fail_at) {
      atomic_store(&calls, 0);
      atomic_store(&mode, operation);
      EXPECT_EQ(na_pages_take(&pool, 1, 1).root, nullptr);
      EXPECT_EQ(errno, ENOMEM);
      EXPECT_TRUE(atomic_load(&pool.roots) == nullptr &&
                  atomic_load(&mapped) == 0);
    }
  }
  atomic_store(&mode, NORMAL);
  na_pages run = na_pages_take(&pool, 1, 1);
  ASSERT_NE(run.root, nullptr);
  EXPECT_TRUE(!na_pages_destroy(&pool) && errno == EBUSY);
  na_pages_give(run);
  atomic_store(&mode, ADVISE);
  atomic_store(&calls, 0);
  fail_at = 0;
  EXPECT_EQ(na_pages_trim(&pool), run.root->capacity - 64U);
  atomic_store(&mode, NORMAL);
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool) && atomic_load(&mapped) == 0);
  ASSERT_TRUE(na_pages_init(&pool, true));
  atomic_store(&mode, ADVISE);
  atomic_store(&calls, 0);
  fail_at = 1; /* THP advice may fail without failing the allocation. */
  run = na_pages_take(&pool, 1, 1);
  ASSERT_TRUE(run.root != nullptr && atomic_load(&calls) == 3);
  atomic_store(&mode, NORMAL);
  na_pages_give(run);
  EXPECT_TRUE(na_pages_destroy(&pool) && atomic_load(&mapped) == 0);
}

static bool guarded(const void *address) {
  FILE *maps = fopen("/proc/self/maps", "r");
  if (maps == nullptr) {
    return false;
  }
  char line[512], permissions[5];
  unsigned long begin = 0, end = 0;
  bool result = false;
  while (fgets(line, sizeof(line), maps) != nullptr) {
    if (sscanf(line, "%lx-%lx %4s", &begin, &end, permissions) == 3 &&
        (uintptr_t)address >= begin && (uintptr_t)address < end) {
      result = permissions[0] == '-' && permissions[1] == '-' &&
               permissions[2] == '-';
      break;
    }
  }
  EXPECT_EQ(fclose(maps), 0);
  return result;
}

static void geometry(bool huge) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, huge));
  const uint32_t counts[] = {1, 17, 64, 65, 513};
  for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); ++i) {
    for (uint32_t align = 1; align <= 1024; align *= 2) {
      na_pages run = na_pages_take(&pool, counts[i], align);
      ASSERT_NE(run.root, nullptr);
      EXPECT_EQ((uintptr_t)static_cast<unsigned char *>(na_pages_data(run)) %
                    ((size_t)align * pool.page),
                0);
      EXPECT_LE(run.first + run.count, run.root->capacity);
      EXPECT_EQ(run.root->capacity % 64U, 0);
      na_pages_give(run);
    }
  }
  empty(&pool);
  for (na_root *root = atomic_load(&pool.roots); root != nullptr;
       root = root->next) {
    uintptr_t meta_end = na_round((uintptr_t)root->slots +
                                      root->capacity * na_slot_size(pool.page),
                                  pool.page);
    EXPECT_TRUE(guarded((unsigned char *)root - 1));
    EXPECT_TRUE(guarded((void *)meta_end));
    EXPECT_TRUE(guarded(root->data - 1));
    EXPECT_TRUE(guarded(root->data + (size_t)root->capacity * pool.page));
  }
  EXPECT_TRUE(na_pages_destroy(&pool) && atomic_load(&mapped) == 0);
}

TEST_F(Pages, Reuse) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages large = na_pages_take(&pool, 129, 1);
  ASSERT_NE(large.root, nullptr);
  na_pages survivor = na_pages_take(&pool, 1, 1);
  EXPECT_TRUE(survivor.root == large.root && survivor.first == 129);
  *(unsigned char *)static_cast<unsigned char *>(na_pages_data(survivor)) = 73;
  na_pages_give(large);
  na_pages small[129];
  for (unsigned i = 0; i < 129; ++i) {
    small[i] = na_pages_take(&pool, 1, 1);
    EXPECT_TRUE(small[i].root == large.root && small[i].first == i);
  }
  for (unsigned i = 0; i < 129; ++i) {
    na_pages_give(small[i]);
  }
  EXPECT_EQ(na_pages_trim(&pool), large.root->capacity - 1U);
  EXPECT_EQ(
      *(unsigned char *)static_cast<unsigned char *>(na_pages_data(survivor)),
      73);
  /* A large hole in a partial root is deliberately unavailable to >64 pages. */
  na_pages other = na_pages_take(&pool, 129, 1);
  ASSERT_TRUE(other.root != nullptr && other.root != survivor.root);
  na_pages_give(survivor);
  na_pages_give(other);
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool) && atomic_load(&mapped) == 0);
}

typedef struct {
  na_pool *pool;
  na_pages run;
} paused;

static void paused_work(void *argument) {
  paused *work = static_cast<paused *>(argument);
  if (atomic_load(&mode) != TRIM_PAUSE) {
    work->run = na_pages_take(work->pool, 1, 1);
  } else {
    (void)na_pages_trim(work->pool);
  }
  return;
}

TEST_F(Pages, Progress) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages seed = na_pages_take(&pool, 65, 1);
  ASSERT_NE(seed.root, nullptr);
  na_pages_give(seed);
  /* Model a paused exclusive claim and saturated reference count. */
  for (uint64_t refs = UINT64_MAX - 1U;; ++refs) {
    atomic_store(&seed.root->refs, refs);
    na_pages peer = na_pages_take(&pool, 1, 1);
    ASSERT_TRUE(peer.root != nullptr && peer.root != seed.root);
    atomic_store(&seed.root->refs, 0);
    na_pages_give(peer);
    if (refs == UINT64_MAX) {
      break;
    }
    EXPECT_TRUE(na_pages_destroy(&pool));
    seed = na_pages_take(&pool, 65, 1);
    ASSERT_NE(seed.root, nullptr);
    na_pages_give(seed);
  }
  EXPECT_TRUE(na_pages_destroy(&pool));
  seed = na_pages_take(&pool, 65, 1);
  ASSERT_NE(seed.root, nullptr);
  na_pages_give(seed);
  for (int operation = FIND_PAUSE; operation <= TRIM_PAUSE; ++operation) {
    atomic_store(&entered, false);
    atomic_store(&proceed, false);
    atomic_store(&mode, operation);
    paused work = {&pool, {}};
    pthread_t thread;
    EXPECT_EQ(pthread_create(&thread, nullptr, run_thread<paused_work>, &work),
              0);
    while (!atomic_load(&entered)) {
    }
    na_pages peer = na_pages_take(&pool, 1, 1);
    EXPECT_EQ(peer.root, seed.root);
    if (operation == TRIM_PAUSE) {
      EXPECT_GE(peer.first, 64);
    }
    *(unsigned char *)static_cast<unsigned char *>(na_pages_data(peer)) = 91;
    atomic_store(&proceed, true);
    EXPECT_EQ(pthread_join(thread, nullptr), 0);
    EXPECT_EQ(
        *(unsigned char *)static_cast<unsigned char *>(na_pages_data(peer)),
        91);
    if (operation == FIND_PAUSE) {
      EXPECT_TRUE(work.run.root == seed.root && work.run.first != peer.first);
      na_pages_give(work.run);
    }
    na_pages_give(peer);
    atomic_store(&mode, NORMAL);
  }
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool) && atomic_load(&mapped) == 0);
}

TEST_F(Pages, Publication) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  atomic_store(&entered, false);
  atomic_store(&proceed, false);
  atomic_store(&mode, MAP_PAUSE);
  paused work = {&pool, {}};
  pthread_t thread;
  EXPECT_EQ(pthread_create(&thread, nullptr, run_thread<paused_work>, &work),
            0);
  while (!atomic_load(&entered)) {
  }
  EXPECT_EQ(atomic_load(&pool.roots), nullptr);
  na_pages peer = na_pages_take(&pool, 1, 1);
  ASSERT_NE(peer.root, nullptr);
  atomic_store(&proceed, true);
  EXPECT_EQ(pthread_join(thread, nullptr), 0);
  ASSERT_TRUE(work.run.root != nullptr && work.run.root != peer.root);
  EXPECT_EQ(atomic_load(&pool.roots), work.run.root);
  EXPECT_EQ(work.run.root->next, peer.root);
  na_pages_give(work.run);
  na_pages_give(peer);
  atomic_store(&mode, NORMAL);
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool) && atomic_load(&mapped) == 0);
}

static void return_work(void *argument) {
  while (!atomic_load(&proceed)) {
  }
  na_pages_give(*(na_pages *)argument);
  return;
}

TEST_F(Pages, RemoteReturns) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages whole = na_pages_take(&pool, 129, 1);
  na_pages tail[4];
  pthread_t threads[4];
  ASSERT_NE(whole.root, nullptr);
  atomic_store(&proceed, false);
  for (unsigned i = 0; i < 4; ++i) {
    tail[i] = na_pages_take(&pool, 9, 1);
    EXPECT_EQ(tail[i].root, whole.root);
    EXPECT_EQ(
        pthread_create(&threads[i], nullptr, run_thread<return_work>, &tail[i]),
        0);
  }
  atomic_store(&proceed, true);
  na_pages_give(whole);
  for (unsigned i = 0; i < 4; ++i) {
    EXPECT_EQ(pthread_join(threads[i], nullptr), 0);
  }
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool) && atomic_load(&mapped) == 0);
}

static void paint(na_pages run, unsigned char value, bool verify) {
  unsigned char *data = static_cast<unsigned char *>(na_pages_data(run));
  for (uint32_t page = 0; page < run.count; ++page) {
    size_t offset = (size_t)page * run.root->page;
    if (verify) {
      EXPECT_TRUE(data[offset] == value &&
                  data[offset + run.root->page - 1U] == value);
    } else {
      data[offset] = value;
      data[offset + run.root->page - 1U] = value;
    }
  }
}

static void allocate_work(void *argument) {
  na_pool *pool = static_cast<na_pool *>(argument);
  const uint32_t counts[] = {1, 3, 17, 63, 64, 65, 129};
  na_pages live[4] = {};
  unsigned char values[4] = {};
  for (uint32_t trial = 0; trial < 2000; ++trial) {
    unsigned slot = trial % 4U;
    if (live[slot].root != nullptr) {
      paint(live[slot], values[slot], true);
      na_pages_give(live[slot]);
    }
    live[slot] = na_pages_take(pool, counts[trial % 7U], 1U << (trial % 8U));
    ASSERT_NE(live[slot].root, nullptr);
    values[slot] = (unsigned char)(1U + trial % 251U);
    paint(live[slot], values[slot], false);
  }
  for (unsigned slot = 0; slot < 4; ++slot) {
    paint(live[slot], values[slot], true);
    na_pages_give(live[slot]);
  }
  return;
}

static void trim_work(void *argument) {
  while (!atomic_load(&stop)) {
    (void)na_pages_trim(static_cast<na_pool *>(argument));
  }
  return;
}

static void concurrent(size_t budget_pages) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages_retain(&pool, budget_pages == SIZE_MAX ? SIZE_MAX
                                                  : budget_pages * pool.page);
  pthread_t workers[4], trimmer;
  EXPECT_EQ(pthread_create(&trimmer, nullptr, run_thread<trim_work>, &pool), 0);
  for (unsigned i = 0; i < 4; ++i) {
    EXPECT_EQ(
        pthread_create(&workers[i], nullptr, run_thread<allocate_work>, &pool),
        0);
  }
  for (unsigned i = 0; i < 4; ++i) {
    EXPECT_EQ(pthread_join(workers[i], nullptr), 0);
  }
  atomic_store(&stop, true);
  EXPECT_EQ(pthread_join(trimmer, nullptr), 0);
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool) && atomic_load(&mapped) == 0);
}

TEST_F(Pages, NativeGeometry) { geometry(false); }
TEST_F(Pages, HugeGeometry) { geometry(true); }

TEST_F(Pages, ConcurrentTrim) { concurrent(SIZE_MAX); }
TEST_F(Pages, ConcurrentBudget) { concurrent(17); }

TEST_F(Pages, RetentionBudgetAndWarmPreference) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages_retain(&pool, 8U * pool.page + pool.page - 1U);
  EXPECT_EQ(pool.retain_limit, 8U);
  EXPECT_EQ(atomic_load(&pool.roots), nullptr);
  na_pages whole = na_pages_take(&pool, 512, 1);
  ASSERT_NE(whole.root, nullptr);
  paint(whole, 53, false);
  na_pages newest = na_pages_take(&pool, 1, 1);
  ASSERT_NE(newest.root, nullptr);
  ASSERT_NE(newest.root, whole.root);
  na_pages_give(whole);
  EXPECT_EQ(atomic_load(&pool.retained), 8U);
  // Prefer warm pages in the older root over virgin holes in the newest root.
  na_pages reused = na_pages_take(&pool, 8, 8);
  ASSERT_EQ(reused.root, whole.root);
  EXPECT_EQ(reused.first, whole.first);
  paint(reused, 53, true);
  EXPECT_EQ(atomic_load(&pool.retained), 0U);
  na_pages_give(reused);
  na_pages_give(newest);
  empty(&pool);
  EXPECT_EQ(atomic_load(&pool.retained), 8U);
  na_pages_retain(&pool, 0);
  EXPECT_EQ(atomic_load(&pool.retained), 0U);
  atomic_store(&mode, ADVISE);
  atomic_store(&calls, 0);
  na_pages_retain(&pool, 0);
  EXPECT_EQ(atomic_load(&calls),
            0U); // Already discarded pages need no new advice.
  atomic_store(&mode, NORMAL);
  ASSERT_TRUE(na_pages_destroy(&pool));
  EXPECT_EQ(atomic_load(&pool.retained), 0U);
}

TEST_F(Pages, PartialRetentionAndLargeClaims) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages_retain(&pool, 65U * pool.page);
  na_pages run = na_pages_take(&pool, 129, 1);
  ASSERT_NE(run.root, nullptr);
  paint(run, 93, false);
  na_root *root = run.root;
  na_pages_give(run);
  EXPECT_EQ(atomic_load(&pool.retained), 65U);
  run = na_pages_take(&pool, 65, 1);
  ASSERT_EQ(run.root, root);
  paint(run, 93, true);
  EXPECT_EQ(atomic_load(&pool.retained), 0U);
  na_pages_give(run);
  run = na_pages_take(&pool, 129,
                      1); // Partially warm run uses the fallback pass.
  ASSERT_EQ(run.root, root);
  EXPECT_EQ(atomic_load(&pool.retained), 0U);
  EXPECT_EQ(static_cast<unsigned char *>(na_pages_data(run))[65U * pool.page],
            0);
  na_pages_give(run);
  na_pages_retain(&pool, SIZE_MAX);
  EXPECT_EQ(atomic_load(&pool.retained), 65U);
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool));
}

TEST_F(Pages, RetentionAdviceFailureCanBeRetried) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages_retain(&pool, 0);
  na_pages run = na_pages_take(&pool, 128, 1);
  ASSERT_NE(run.root, nullptr);
  atomic_store(&mode, ADVISE);
  atomic_store(&calls, 0);
  fail_at = 0;
  na_pages_give(run);
  EXPECT_EQ(atomic_load(&pool.retained), 128U);
  empty(&pool);
  atomic_store(&mode, NORMAL);
  na_pages_retain(&pool, 0);
  EXPECT_EQ(atomic_load(&pool.retained), 0U);
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool));
}

static void give_now(void *argument) {
  na_pages_give(*static_cast<na_pages *>(argument));
}

TEST_F(Pages, PausedDiscardKeepsReturnExclusive) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages_retain(&pool, 4U * pool.page);
  na_pages run = na_pages_take(&pool, 8, 1);
  ASSERT_NE(run.root, nullptr);
  atomic_store(&mode, TRIM_PAUSE);
  pthread_t worker;
  ASSERT_EQ(pthread_create(&worker, nullptr, run_thread<give_now>, &run), 0);
  while (!atomic_load(&entered)) {
  }
  EXPECT_EQ(atomic_load(&pool.retained),
            4U); // Credits precede page publication.
  na_pages peer = na_pages_take(&pool, 1, 1);
  EXPECT_EQ(peer.root, run.root);
  EXPECT_GE(peer.first, 8U);
  if (peer.root != nullptr) {
    paint(peer, 73, false);
  }
  atomic_store(&proceed, true);
  EXPECT_EQ(pthread_join(worker, nullptr), 0);
  atomic_store(&mode, NORMAL);
  if (peer.root != nullptr) {
    paint(peer, 73, true);
    na_pages_give(peer);
  }
  EXPECT_EQ(atomic_load(&pool.retained), 4U);
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool));
}

TEST_F(Pages, WarmHintMayBecomeColdBeforeClaim) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  na_pages run = na_pages_take(&pool, 65, 1);
  ASSERT_NE(run.root, nullptr);
  na_pages_give(run);
  atomic_store(&mode, FIND_PAUSE);
  paused work = {&pool, {}};
  pthread_t worker;
  ASSERT_EQ(pthread_create(&worker, nullptr, run_thread<paused_work>, &work),
            0);
  while (!atomic_load(&entered)) {
  }
  EXPECT_EQ(na_pages_trim(&pool), run.root->capacity);
  EXPECT_EQ(atomic_load(&pool.retained), 0U);
  atomic_store(&proceed, true);
  EXPECT_EQ(pthread_join(worker, nullptr), 0);
  atomic_store(&mode, NORMAL);
  ASSERT_EQ(work.run.root, run.root);
  EXPECT_EQ(atomic_load(&pool.retained), 0U);
  na_pages_give(work.run);
  empty(&pool);
  EXPECT_TRUE(na_pages_destroy(&pool));
}
