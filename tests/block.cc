#include "support.h"

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <vector>

enum { NORMAL, BEFORE_POST, AFTER_POST, INDEX_RACE, WAITING };
static _Atomic int mode;
static _Atomic bool entered, proceed, stop;

extern "C" void __real_na_post(const na_span *, uint32_t);
extern "C" void *__real_na_vm_map(size_t, size_t, size_t, bool);

static void pause_at(int point) {
  if (atomic_compare_exchange_strong(&mode, &point, WAITING)) {
    atomic_store(&entered, true);
    while (!atomic_load(&proceed)) {
    }
  }
}

extern "C" void __wrap_na_post(const na_span *span, uint32_t first) {
  pause_at(BEFORE_POST);
  __real_na_post(span, first);
  pause_at(AFTER_POST); /* Deliberately no later access to span. */
}

extern "C" void *__wrap_na_vm_map(size_t bytes, size_t alignment, size_t page,
                                  bool huge) {
  void *result = __real_na_vm_map(bytes, alignment, page, huge);
  if (bytes == page) {
    pause_at(INDEX_RACE);
  }
  return result;
}

class Block : public testing::Test {
protected:
  void SetUp() override {
    atomic_store(&mode, NORMAL);
    atomic_store(&entered, false);
    atomic_store(&proceed, false);
    atomic_store(&stop, false);
  }
};

TEST_F(Block, ExactSlotIndex) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  pool.page =
      65536; // Exercise every supported stride without touching payload.
  const uint32_t indices[] = {
      0, 1, 2, 63, 64, 127, 2047, 65537, UINT32_MAX - 1U, UINT32_MAX};
  for (uint32_t odd : {1U, 3U, 5U, 7U}) {
    for (uint32_t stride = odd; stride <= 65536; stride *= 2) {
      if (stride < 16) {
        continue;
      }
      na_block *block = na_block_open(&pool, 1, stride, false, 1);
      ASSERT_NE(block, nullptr);
      for (uint32_t index : indices) {
        if (index <= SIZE_MAX / stride) {
          size_t offset = (size_t)index * stride;
          ASSERT_EQ(na_block_index(offset, block), offset / stride)
              << "stride=" << stride << " index=" << index;
        }
      }
      EXPECT_TRUE(na_block_close(block));
    }
  }
  EXPECT_TRUE(na_pages_destroy(&pool));
}

TEST_F(Block, FixedObjectsCrossPages) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  for (uint32_t pages : {2U, 4U}) {
    for (uint32_t stride : {80U, 192U}) {
      na_block *block = na_block_open(&pool, pages, stride, false, 1);
      ASSERT_NE(block, nullptr);
      std::vector<void *> pointers;
      bool crossed = false;
      for (uint32_t i = 0; i < block->span.capacity; ++i) {
        auto *pointer =
            static_cast<unsigned char *>(na_block_take(block, 1, 1));
        ASSERT_NE(pointer, nullptr);
        EXPECT_EQ(na_block_find(&pool, pointer), block);
        EXPECT_EQ(na_block_find(&pool, pointer + stride - 1U), block);
        crossed |= (uintptr_t)pointer / pool.page !=
                   (uintptr_t)(pointer + stride - 1U) / pool.page;
        pointer[0] = 73;
        pointer[stride - 1U] = 91;
        pointers.push_back(pointer);
      }
      EXPECT_TRUE(crossed);
      EXPECT_EQ(na_block_take(block, 1, 1), nullptr);
      // A last survivor must keep the whole span and its routing alive.
      for (size_t i = 0; i + 1U < pointers.size(); ++i) {
        if (i % 2U == 0) {
          na_block_post(&pool, pointers[i]);
        } else {
          na_block_give(block, pointers[i]);
        }
      }
      EXPECT_FALSE(na_block_close(block)); // Collects posted returns too.
      auto *last = static_cast<unsigned char *>(pointers.back());
      EXPECT_EQ(last[0], 73);
      EXPECT_EQ(last[stride - 1U], 91);
      EXPECT_EQ(na_block_find(&pool, last + stride - 1U), block);
      na_block_post(&pool, last);
      EXPECT_TRUE(na_block_close(block));
    }
  }
  EXPECT_TRUE(na_pages_destroy(&pool));
}

TEST_F(Block, Geometry) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  EXPECT_TRUE(na_block_open(&pool, 0, 16, false, 1) == nullptr &&
              errno == EINVAL);
  EXPECT_TRUE(na_block_open(&pool, 1, 0, false, 1) == nullptr &&
              errno == EINVAL);
  EXPECT_TRUE(na_block_open(&pool, 1, 16, true, 1) == nullptr &&
              errno == EINVAL);
  for (uint32_t stride : {17U, 18U, 31U, 176U}) {
    EXPECT_EQ(na_block_open(&pool, 1, stride, false, 1), nullptr);
    EXPECT_EQ(errno, EINVAL);
  }
  EXPECT_TRUE(na_block_open(&pool, UINT32_MAX, 16, false, 1) == nullptr &&
              errno == EINVAL);
  EXPECT_TRUE(atomic_load(&pool.roots) == nullptr &&
              atomic_load(&pool.index) == nullptr);
  na_block *medium = na_block_open(&pool, 16, 128, true, 1);
  ASSERT_TRUE(medium != nullptr && na_block_empty(medium));
  na_root *root = na_root_find(&pool, medium->data);
  unsigned char *base = medium->data;
  EXPECT_EQ((uintptr_t)medium % 64U, 0);
  EXPECT_EQ((uintptr_t)(medium + 1) % 64U, 0);
  EXPECT_EQ((uintptr_t)medium->span.returned % 64U, 0);
  memset(medium->span.length, 0xA5,
         (size_t)medium->span.capacity * sizeof(uint32_t));
  unsigned char *a = static_cast<unsigned char *>(na_block_take(medium, 17, 4));
  unsigned char *b = static_cast<unsigned char *>(na_block_take(medium, 70, 1));
  ASSERT_EQ(a, base);
  ASSERT_EQ(b, base + 17U * 128U);
  for (uint32_t i = 0; i < medium->span.capacity; ++i) {
    EXPECT_EQ(medium->span.length[i], (i == 0    ? 17U
                                       : i == 17 ? 70U
                                                 : UINT32_C(0xA5A5A5A5)));
  }
  memset(a, 91, 17U * 128U);
  memset(b, 73, 70U * 128U);
  EXPECT_EQ(na_block_find(&pool, a), medium);
  EXPECT_EQ(na_block_find(&pool, b + 70U * 128U - 1U), medium);
  EXPECT_TRUE(!na_block_close(medium) && errno == EBUSY);
  EXPECT_TRUE(!na_pages_destroy(&pool) && errno == EBUSY);
  na_block_post(&pool, b);
  EXPECT_FALSE(na_block_empty(medium));
  EXPECT_TRUE(na_block_collect(medium) == 1 && !na_block_empty(medium));
  EXPECT_TRUE(a[0] == 91 && a[17U * 128U - 1U] == 91);
  na_block_give(medium, a);
  EXPECT_TRUE(na_block_close(medium));
  EXPECT_EQ(na_block_find(&pool, base),
            nullptr); /* Quiescent route inspection. */
  na_block *small[16];
  for (unsigned i = 0; i < 16; ++i) {
    small[i] = na_block_open(&pool, 1, 16U * (1U + i % 8U), false, 1);
    ASSERT_TRUE(small[i] != nullptr &&
                na_root_find(&pool, small[i]->data) == root);
    EXPECT_EQ(small[i]->data, base + (size_t)i * pool.page);
    void *pointer = static_cast<unsigned char *>(na_block_take(small[i], 1, 1));
    ASSERT_TRUE(pointer != nullptr &&
                na_block_find(&pool, pointer) == small[i]);
    na_block_post(&pool, pointer);
  }
  for (unsigned i = 0; i < 16; ++i) {
    EXPECT_TRUE(na_block_close(small[i])); /* Drains its final remote return. */
  }
  medium = na_block_open(&pool, 16, 128, true, 1);
  ASSERT_TRUE(medium != nullptr && medium->data == base &&
              medium->span.hint == 0);
  a = static_cast<unsigned char *>(
      na_block_take(medium, medium->span.capacity, 1));
  EXPECT_TRUE(a == base && static_cast<unsigned char *>(
                               na_block_take(medium, 1, 1)) == nullptr);
  EXPECT_EQ(na_block_find(&pool, a + (size_t)16 * pool.page - 1U), medium);
  na_block_post(&pool, a);
  EXPECT_TRUE(na_block_close(medium));
  EXPECT_TRUE(na_pages_destroy(&pool));
}

TEST_F(Block, WidePageRoutingAndRetyping) {
  for (size_t page = na_vm_page(); page <= 65536; page *= 2) {
    na_pool pool;
    ASSERT_TRUE(na_pages_init(&pool, false));
    pool.page = page; // Geometry simulation; physical pages remain native.
    na_pages prefix = na_pages_take(&pool, 1, 1);
    ASSERT_NE(prefix.root, nullptr);
    na_root *root = prefix.root;
    unsigned char *end = root->data + (size_t)root->capacity * page;
    EXPECT_FALSE(na_root_contains(nullptr, root->data));
    EXPECT_FALSE(na_root_contains(root, nullptr));
    EXPECT_FALSE(na_root_contains(root, root->data - 1));
    EXPECT_TRUE(na_root_contains(root, root->data));
    EXPECT_TRUE(na_root_contains(root, end - 1));
    EXPECT_FALSE(na_root_contains(root, end));
    EXPECT_EQ(na_root_find(&pool, root->data - 1), nullptr);
    EXPECT_EQ(na_root_find(&pool, end - 1), root);
    EXPECT_EQ(na_root_find(&pool, end), nullptr);
    for (uint32_t stride : {28U, 80U, 128U, (uint32_t)page}) {
      SCOPED_TRACE(page);
      SCOPED_TRACE(stride);
      na_block *block = na_block_open(&pool, 3, stride, stride == page, 1);
      ASSERT_NE(block, nullptr);
      ASSERT_EQ(na_root_find(&pool, block->data), root);
      unsigned char *base = root->data + page;
      ASSERT_EQ(block->data, base); // Use a nonzero descriptor-slot index.
      uint32_t capacity = (uint32_t)(3U * page / stride);
      for (uint32_t i = 0; i < capacity; ++i) {
        auto *pointer =
            static_cast<unsigned char *>(na_block_take(block, 1, 1));
        ASSERT_EQ(pointer, base + (size_t)i * stride);
        EXPECT_EQ(na_block_find(&pool, pointer), block);
        EXPECT_EQ(na_block_find(&pool, pointer + stride - 1U), block);
      }
      for (uint32_t i = 0; i < capacity; ++i) {
        void *pointer = base + (size_t)i * stride;
        if (i % 2U == 0) {
          na_block_give(block, pointer);
        } else {
          na_block_post(&pool, pointer);
        }
      }
      EXPECT_EQ(na_block_collect(block), capacity / 2U);
      EXPECT_TRUE(na_block_empty(block));
      EXPECT_TRUE(na_block_close(block));
    }
    na_pages_give(prefix);
    EXPECT_TRUE(na_pages_destroy(&pool));
  }
}

TEST_F(Block, Directory) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  EXPECT_EQ(na_root_find(&pool, &pool), nullptr);
  na_pages runs[NA_BUCKETS + 1];
  uint32_t count = (uint32_t)((UINT64_C(1) << NA_ROOT_SHIFT) / pool.page);
  if (count < 64) {
    count = 64;
  }
  for (unsigned i = 0; i < NA_BUCKETS + 1U; ++i) {
    runs[i] = na_pages_take(&pool, count, 1);
    ASSERT_NE(runs[i].root, nullptr);
  }
  bool collision = false;
  na_index *index = atomic_load(&pool.index);
  for (unsigned key = 0; key < NA_BUCKETS; ++key) {
    na_link *head = atomic_load(&index->buckets[key]);
    collision |= head != nullptr && head->next != nullptr;
  }
  EXPECT_TRUE(collision);
  for (unsigned i = 0; i < NA_BUCKETS + 1U; ++i) {
    unsigned char *data = static_cast<unsigned char *>(na_pages_data(runs[i]));
    EXPECT_EQ(na_root_find(&pool, data), runs[i].root);
    EXPECT_EQ(na_root_find(&pool, data + (size_t)count * pool.page - 1U),
              runs[i].root);
    EXPECT_EQ(na_root_find(&pool, data - 1), nullptr);
    EXPECT_EQ(na_root_find(&pool, runs[i].root), nullptr);
    EXPECT_EQ(
        na_root_find(&pool, (void *)((uintptr_t)data ^ (UINT64_C(1) << 60))),
        nullptr);
    na_pages_give(runs[i]);
  }
  na_pages large = na_pages_take(&pool, 3U * count + 1U, 1);
  ASSERT_NE(large.root, nullptr);
  for (size_t i = 0; i < na_links_count(large.root); ++i) {
    unsigned char *data = large.root->data + (i << NA_ROOT_SHIFT);
    EXPECT_EQ(na_root_find(&pool, data), large.root);
    EXPECT_EQ(na_root_find(&pool, data + (UINT64_C(1) << NA_ROOT_SHIFT) - 1U),
              large.root);
  }
  na_pages_give(large);
  EXPECT_TRUE(na_pages_destroy(&pool));
  EXPECT_TRUE(atomic_load(&pool.index) == nullptr &&
              na_root_find(&pool, &pool) == nullptr);
}

typedef struct {
  na_pool *pool;
  void *pointer;
  na_block *block;
} job;

static void post_work(void *argument) {
  job *work = static_cast<job *>(argument);
  na_block_post(work->pool, work->pointer);
  return;
}

static void pause_setup(int point) {
  atomic_store(&entered, false);
  atomic_store(&proceed, false);
  atomic_store(&mode, point);
}

static void lifetime(bool checked) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  for (int point = BEFORE_POST; point <= AFTER_POST; ++point) {
    na_block *block = na_block_open(&pool, 16, 128, true, 1);
    ASSERT_NE(block, nullptr);
    unsigned char *base = block->data;
    job work = {&pool,
                static_cast<unsigned char *>(na_block_take(block, 17, 1)),
                nullptr};
    ASSERT_NE(work.pointer, nullptr);
    pause_setup(point);
    pthread_t thread;
    EXPECT_EQ(pthread_create(&thread, nullptr, run_thread<post_work>, &work),
              0);
    while (!atomic_load(&entered)) {
    }
    if (point == BEFORE_POST) {
      EXPECT_TRUE(!na_block_close(block) && errno == EBUSY);
      atomic_store(&proceed, true);
      EXPECT_EQ(pthread_join(thread, nullptr), 0);
    }
    if (checked) {
      EXPECT_TRUE(na_block_close(block));
    } else {
      EXPECT_EQ(na_block_collect(block), 1U);
      EXPECT_TRUE(na_block_empty(block));
      na_block_retire(block);
    }
    na_block *fresh = na_block_open(&pool, 1, 16, false, 1);
    ASSERT_TRUE(fresh != nullptr && fresh->data == base);
    unsigned char *pointer =
        static_cast<unsigned char *>(na_block_take(fresh, 1, 1));
    ASSERT_NE(pointer, nullptr);
    memset(pointer, 42, 16);
    if (point == AFTER_POST) {
      atomic_store(&proceed, true);
      EXPECT_EQ(pthread_join(thread, nullptr), 0);
    }
    EXPECT_TRUE(pointer[0] == 42 && !na_block_empty(fresh));
    na_block_give(fresh, pointer);
    EXPECT_TRUE(na_block_close(fresh));
    atomic_store(&mode, NORMAL);
  }
  EXPECT_TRUE(na_pages_destroy(&pool));
}

TEST_F(Block, Lifetime) {
  lifetime(true);
  lifetime(false);
}

static void open_work(void *argument) {
  job *work = static_cast<job *>(argument);
  work->block = na_block_open(work->pool, 1, 16, false, 1);
  return;
}

TEST_F(Block, IndexRace) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  pause_setup(INDEX_RACE);
  job work = {&pool, nullptr, nullptr};
  pthread_t thread;
  EXPECT_EQ(pthread_create(&thread, nullptr, run_thread<open_work>, &work), 0);
  while (!atomic_load(&entered)) {
  }
  na_block *peer = na_block_open(&pool, 1, 32, false, 1);
  ASSERT_NE(peer, nullptr);
  atomic_store(&proceed, true);
  EXPECT_EQ(pthread_join(thread, nullptr), 0);
  ASSERT_TRUE(work.block != nullptr && na_root_find(&pool, work.block->data) !=
                                           na_root_find(&pool, peer->data));
  void *a = static_cast<unsigned char *>(na_block_take(peer, 1, 1));
  void *b = static_cast<unsigned char *>(na_block_take(work.block, 1, 1));
  EXPECT_TRUE(na_block_find(&pool, a) == peer &&
              na_block_find(&pool, b) == work.block);
  na_block_post(&pool, a);
  na_block_post(&pool, b);
  EXPECT_TRUE(na_block_close(peer) && na_block_close(work.block));
  atomic_store(&mode, NORMAL);
  EXPECT_TRUE(na_pages_destroy(&pool));
}

static void churn_work(void *argument) {
  na_pool *pool = static_cast<na_pool *>(argument);
  for (unsigned trial = 0; trial < 2000; ++trial) {
    bool variable = trial % 2U != 0;
    na_block *block = na_block_open(pool, variable ? 16U : 1U,
                                    variable ? 128U : 16U, variable, 1);
    ASSERT_NE(block, nullptr);
    uint32_t count = variable ? 17U : 1U;
    unsigned char *pointer =
        static_cast<unsigned char *>(na_block_take(block, count, 1));
    ASSERT_TRUE(pointer != nullptr && na_block_find(pool, pointer) == block);
    memset(pointer, 91, (size_t)count * block->stride);
    EXPECT_TRUE(pointer[0] == 91 &&
                pointer[(size_t)count * block->stride - 1U] == 91);
    na_block_post(pool, pointer);
    EXPECT_TRUE(na_block_close(block));
  }
  return;
}

static void trim_work(void *argument) {
  while (!atomic_load(&stop)) {
    (void)na_pages_trim(static_cast<na_pool *>(argument));
  }
  return;
}

TEST_F(Block, ConcurrentTrim) {
  na_pool pool;
  ASSERT_TRUE(na_pages_init(&pool, false));
  pthread_t threads[4];
  pthread_t trimmer;
  EXPECT_EQ(pthread_create(&trimmer, nullptr, run_thread<trim_work>, &pool), 0);
  for (unsigned i = 0; i < 4; ++i) {
    EXPECT_EQ(
        pthread_create(&threads[i], nullptr, run_thread<churn_work>, &pool), 0);
  }
  for (unsigned i = 0; i < 4; ++i) {
    EXPECT_EQ(pthread_join(threads[i], nullptr), 0);
  }
  atomic_store(&stop, true);
  EXPECT_EQ(pthread_join(trimmer, nullptr), 0);
  EXPECT_TRUE(na_pages_destroy(&pool));
}
