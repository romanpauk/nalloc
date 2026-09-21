#include "support.h"
#include <algorithm>
#include <latch>
#include <vector>

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>

static _Atomic int fail_key, fail_set, fail_map, mappings;
static _Atomic bool pause_claim, entered, proceed;
static _Atomic(na_heap *) reenter_heap;
static void *nested_allocation;
extern "C" int __real_pthread_key_create(pthread_key_t *, void (*)(void *));
extern "C" int __real_pthread_setspecific(pthread_key_t, const void *);
extern "C" void *__real_na_vm_map(size_t, size_t, size_t, bool);
extern "C" uint32_t __real_na_reserve(_Atomic uint64_t *, uint32_t, uint32_t,
                                      uint64_t);

// TSan itself creates keys before its tracing state exists. Keep only these
// startup wrappers uninstrumented; their failure controls remain atomic.
extern "C" __attribute__((disable_sanitizer_instrumentation)) int
__wrap_pthread_key_create(pthread_key_t *key, void (*destructor)(void *)) {
  int error = atomic_exchange(&fail_key, 0);
  return error == 0 ? __real_pthread_key_create(key, destructor) : error;
}
extern "C" __attribute__((disable_sanitizer_instrumentation)) int
__wrap_pthread_setspecific(pthread_key_t key, const void *value) {
  na_heap *heap = atomic_exchange(&reenter_heap, nullptr);
  if (heap != nullptr) {
    nested_allocation = na_heap_calloc(heap, 1, 73);
  }
  int error = atomic_exchange(&fail_set, 0);
  return error == 0 ? __real_pthread_setspecific(key, value) : error;
}
extern "C" void *__wrap_na_vm_map(size_t bytes, size_t alignment, size_t page,
                                  bool huge) {
  int call = atomic_fetch_add(&mappings, 1) + 1;
  if (call == atomic_load(&fail_map)) {
    errno = ENOMEM;
    return nullptr;
  }
  return __real_na_vm_map(bytes, alignment, page, huge);
}
extern "C" uint32_t __wrap_na_reserve(_Atomic uint64_t *word, uint32_t count,
                                      uint32_t alignment, uint64_t allowed) {
  uint32_t bit = __real_na_reserve(word, count, alignment, allowed);
  if (bit != 64 && atomic_exchange(&pause_claim, false)) {
    atomic_store(&entered, true);
    while (!atomic_load(&proceed)) {
    }
  }
  return bit;
}

class Heap : public testing::Test {
protected:
  na_heap heap{};
  void SetUp() override {
    atomic_store(&fail_key, 0);
    atomic_store(&fail_set, 0);
    atomic_store(&fail_map, 0);
    atomic_store(&mappings, 0);
    atomic_store(&pause_claim, false);
    atomic_store(&entered, false);
    atomic_store(&proceed, false);
    atomic_store(&reenter_heap, nullptr);
    nested_allocation = nullptr;
    ASSERT_TRUE(na_heap_init(&heap, false));
  }
  void TearDown() override {
    EXPECT_TRUE(na_heap_detach(&heap));
    EXPECT_TRUE(na_heap_destroy(&heap));
  }
};

TEST_F(Heap, RegistrationReentryAndFailedRegistration) {
  for (int error : {0, ENOMEM}) {
    atomic_store(&reenter_heap, &heap);
    atomic_store(&fail_set, error);
    void *pointer = na_heap_alloc(&heap, 17);
    ASSERT_NE(nested_allocation, nullptr);
    EXPECT_EQ(static_cast<unsigned char *>(nested_allocation)[72], 0);
    if (error == 0) {
      ASSERT_NE(pointer, nullptr);
      EXPECT_NE(pthread_getspecific(heap.key), nullptr);
    } else {
      EXPECT_EQ(pointer, nullptr);
      EXPECT_EQ(errno, ENOMEM);
      EXPECT_EQ(pthread_getspecific(heap.key), nullptr);
    }
    na_heap_free(&heap, pointer);
    na_heap_free(&heap, nested_allocation);
    EXPECT_TRUE(na_heap_detach(&heap));
  }
  void *pointer = na_heap_alloc(&heap, 17);
  ASSERT_NE(pointer, nullptr);
  na_heap_free(&heap, pointer);
}

TEST_F(Heap, LazySetupAndFailures) {
  EXPECT_EQ(atomic_load(&mappings), 0);
  EXPECT_EQ(na_heap_alloc(&heap, SIZE_MAX), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  na_heap_free(&heap, nullptr);
  EXPECT_EQ(pthread_getspecific(heap.key), nullptr);
  EXPECT_EQ(atomic_load(&mappings), 0);
  na_heap other;
  atomic_store(&fail_key, EAGAIN);
  EXPECT_FALSE(na_heap_init(&other, false));
  EXPECT_EQ(errno, EAGAIN);
  atomic_store(&fail_set, ENOMEM);
  EXPECT_EQ(na_heap_alloc(&heap, 16), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(pthread_getspecific(heap.key), nullptr);
  EXPECT_EQ(atomic_load(&heap.pool.roots), nullptr);
  void *pointer = na_heap_alloc(&heap, 16);
  ASSERT_NE(pointer, nullptr);
  void *record = pthread_getspecific(heap.key);
  atomic_store(&fail_set, ENOMEM);
  EXPECT_FALSE(na_heap_detach(&heap));
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(pthread_getspecific(heap.key), record);
  na_heap_free(&heap, pointer);
  ASSERT_TRUE(na_heap_detach(&heap));
  pointer = na_heap_alloc(&heap, 16);
  ASSERT_NE(pointer, nullptr);
  EXPECT_EQ(pthread_getspecific(heap.key), record);
  na_heap_free(&heap, pointer);
}

struct cold_start {
  std::latch ready{4}, start{1};
};

static void default_allocation(void *argument) {
  auto *work = static_cast<cold_start *>(argument);
  na_heap *heap = na_heap_default();
  EXPECT_EQ(heap, nullptr);
  work->ready.count_down();
  work->start.wait();
  void *pointer = na_heap_alloc(nullptr, 2176);
  ASSERT_NE(pointer, nullptr);
  heap = na_heap_default();
  ASSERT_NE(heap, nullptr);
  memset(pointer, 37, 2176);
  EXPECT_GE(na_heap_usable_size(heap, pointer), 2176U);
  na_heap_free(heap, pointer);
}

TEST_F(Heap, ExhaustedDefaultHeapInitializesOnTheSlowPath) {
  if (na_heap_default() != nullptr) {
    GTEST_SKIP() << "Cold process initialization is tested once per process.";
  }
  EXPECT_EQ(na_heap_default(), nullptr);
  atomic_store(&fail_map, 1);
  EXPECT_EQ(na_heap_alloc(nullptr, 16), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(na_heap_default(), nullptr);
  atomic_store(&fail_map, 0);
  cold_start work;
  pthread_t threads[4];
  for (auto &thread : threads) {
    ASSERT_EQ(
        pthread_create(&thread, nullptr, run_thread<default_allocation>, &work),
        0);
  }
  work.ready.wait();
  work.start.count_down();
  for (auto &thread : threads) {
    EXPECT_EQ(pthread_join(thread, nullptr), 0);
  }
  // Querying the process heap does not register this calling thread.
  EXPECT_EQ(pthread_getspecific(na_heap_default()->key), nullptr);
}

TEST_F(Heap, SmallAlignedDefaultInitializesAndRetries) {
  if (na_heap_default() != nullptr) {
    GTEST_SKIP() << "Cold process initialization is tested once per process.";
  }
  atomic_store(&fail_map, 1);
  EXPECT_EQ(na_heap_aligned_alloc(nullptr, 64, 17), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(na_heap_default(), nullptr);
  atomic_store(&fail_map, 0);
  void *pointer = na_heap_aligned_alloc(nullptr, 64, 17);
  ASSERT_NE(pointer, nullptr);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer) % 64U, 0U);
  EXPECT_GE(na_heap_usable_size(nullptr, pointer), 17U);
  memset(pointer, 37, 17);
  na_heap_free(nullptr, pointer);
  ASSERT_NE(na_heap_default(), nullptr);
  EXPECT_TRUE(na_heap_detach(na_heap_default()));
}

TEST_F(Heap, DefaultEntrySurvivesHeapSwitchingAndMaintenance) {
  const size_t sizes[] = {16, 80, 2176, 65537};
  na_heap *process = nullptr;
  void *record = nullptr;
  for (unsigned step = 0; step < 520; ++step) {
    size_t size = sizes[step % 4U];
    auto *first = static_cast<unsigned char *>(na_heap_alloc(nullptr, size));
    ASSERT_NE(first, nullptr);
    process = na_heap_default();
    ASSERT_NE(process, nullptr);
    if (record == nullptr) {
      record = pthread_getspecific(process->key);
      ASSERT_NE(record, nullptr);
    }
    first[0] = 79;
    first[size - 1U] = 79;
    void *other = na_heap_alloc(&heap, size);
    ASSERT_NE(other, nullptr);
    void *second = na_heap_alloc(nullptr, size);
    ASSERT_NE(second, nullptr);
    EXPECT_NE(first, second);
    EXPECT_EQ(pthread_getspecific(process->key), record);
    na_block *second_block = na_block_find(&process->pool, second);
    na_block *other_block = na_block_find(&heap.pool, other);
    ASSERT_NE(second_block, nullptr);
    ASSERT_NE(other_block, nullptr);
    EXPECT_EQ(na_root_find(&process->pool, second_block->data)->pool,
              &process->pool);
    EXPECT_EQ(na_root_find(&heap.pool, other_block->data)->pool, &heap.pool);
    EXPECT_EQ(first[0], 79);
    EXPECT_EQ(first[size - 1U], 79);
    na_heap_free(process, first);
    na_heap_free(process, second);
    na_heap_free(&heap, other);
  }
  EXPECT_TRUE(na_heap_detach(process));
}

static void retry_default_record(na_heap *process, void *live, void *record) {
  na_block *block = na_block_find(&process->pool, live);
  ASSERT_NE(block, nullptr);
  ASSERT_EQ(atomic_load(&block->owner), 0U);
  // Take ownership before the process heap can reclaim its old thread record.
  ASSERT_EQ(na_block_adopt(&process->pool), block);
  void *next = na_heap_alloc(nullptr, 80);
  ASSERT_NE(next, nullptr);
  EXPECT_NE(na_block_find(&process->pool, next), block);
  EXPECT_EQ(pthread_getspecific(process->key), record);
  na_heap_free(process, live);
  EXPECT_FALSE(na_block_empty(block));
  EXPECT_EQ(na_block_collect(block), 1U);
  EXPECT_TRUE(na_block_close(block));
  na_heap_free(process, next);
  EXPECT_TRUE(na_heap_detach(process));
}

TEST_F(Heap, DefaultEntryClearsDetachedRecord) {
  void *live = na_heap_alloc(nullptr, 80);
  ASSERT_NE(live, nullptr);
  na_heap *process = na_heap_default();
  void *record = pthread_getspecific(process->key);
  ASSERT_NE(record, nullptr);
  ASSERT_TRUE(na_heap_detach(process));
  EXPECT_EQ(pthread_getspecific(process->key), nullptr);
  retry_default_record(process, live, record);
}

TEST_F(Heap, DefaultEntryClearsFailedRegistration) {
  void *warm = na_heap_alloc(nullptr, 80);
  ASSERT_NE(warm, nullptr);
  na_heap *process = na_heap_default();
  void *record = pthread_getspecific(process->key);
  ASSERT_NE(record, nullptr);
  na_heap_free(process, warm);
  ASSERT_TRUE(na_heap_detach(process));
  atomic_store(&reenter_heap, process);
  atomic_store(&fail_set, ENOMEM);
  EXPECT_EQ(na_heap_alloc(nullptr, 80), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  ASSERT_NE(nested_allocation, nullptr);
  EXPECT_EQ(pthread_getspecific(process->key), nullptr);
  retry_default_record(process, nested_allocation, record);
}

TEST_F(Heap, DefaultAPIAcrossHeapSwitchAndDetach) {
  void *first = na_heap_alloc(nullptr, 80);
  ASSERT_NE(first, nullptr);
  na_heap *process = na_heap_default();
  void *second = na_heap_calloc(nullptr, 1, 176);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(static_cast<unsigned char *>(second)[175], 0);
  EXPECT_GE(na_heap_usable_size(nullptr, second), 176U);
  EXPECT_EQ(na_heap_realloc(nullptr, second, 128), second);
  memset(second, 37, 176);
  void *grown = na_heap_realloc(nullptr, second, 257);
  ASSERT_NE(grown, nullptr);
  second = grown;
  EXPECT_EQ(static_cast<unsigned char *>(second)[0], 37);
  EXPECT_EQ(static_cast<unsigned char *>(second)[175], 37);
  void *other = na_heap_alloc(&heap, 80);
  ASSERT_NE(second, nullptr);
  ASSERT_NE(other, nullptr);
  na_block *first_block = na_block_find(&process->pool, first);
  na_block *second_block = na_block_find(&process->pool, second);
  ASSERT_NE(first_block, nullptr);
  ASSERT_NE(second_block, nullptr);
  // Cache a root from the explicit heap before returning a process object.
  EXPECT_GE(na_heap_usable_size(&heap, other), 80U);
  errno = ERANGE;
  na_heap_free(nullptr, first);
  EXPECT_EQ(errno, ERANGE);
  EXPECT_TRUE(na_block_empty(first_block));
  EXPECT_EQ(na_block_collect(first_block), 0U);
  void *last = na_heap_aligned_alloc(nullptr, 64, 16);
  ASSERT_NE(last, nullptr);
  EXPECT_EQ((uintptr_t)last % 64U, 0U);
  // The process record and its containing root are now cached together.
  na_heap_free(nullptr, second);
  EXPECT_TRUE(na_block_empty(second_block));
  EXPECT_EQ(na_block_collect(second_block), 0U);
  na_block *last_block = na_block_find(&process->pool, last);
  ASSERT_NE(last_block, nullptr);
  ASSERT_TRUE(na_heap_detach(process));
  na_heap_free(nullptr, last);
  EXPECT_EQ(pthread_getspecific(process->key), nullptr);
  EXPECT_EQ(na_block_collect(last_block), 1U);
  na_heap_collect(process);
  EXPECT_EQ(pthread_getspecific(process->key), nullptr);
  na_heap_free(&heap, other);
}

TEST_F(Heap, MappingFailureRecovery) {
  for (int fail = 1; fail <= 4; ++fail) {
    na_heap other;
    ASSERT_TRUE(na_heap_init(&other, false));
    atomic_store(&mappings, 0);
    atomic_store(&fail_map, fail);
    EXPECT_EQ(na_heap_alloc(&other, 16), nullptr);
    EXPECT_EQ(errno, ENOMEM);
    atomic_store(&fail_map, 0);
    void *pointer = na_heap_alloc(&other, 16);
    ASSERT_NE(pointer, nullptr);
    na_heap_free(&other, pointer);
    EXPECT_TRUE(na_heap_detach(&other));
    EXPECT_TRUE(na_heap_destroy(&other));
  }
}

TEST_F(Heap, EverySmallSizeAndVariableBoundaries) {
  const uint32_t strides[] = {16,  32,  48,  64,   80,   96,   112,  128,
                              160, 192, 224, 256,  320,  384,  448,  512,
                              640, 768, 896, 1024, 1280, 1536, 1792, 2048};
  size_t key = 0;
  std::vector<void *> pointers;
  for (size_t size = 0; size <= 2048; ++size) {
    if (size > strides[key]) {
      ++key;
    }
    auto *pointer = static_cast<unsigned char *>(na_heap_alloc(&heap, size));
    ASSERT_NE(pointer, nullptr) << size;
    EXPECT_EQ((uintptr_t)pointer % 16U, 0);
    na_block *block = na_block_find(&heap.pool, pointer);
    ASSERT_NE(block, nullptr);
    EXPECT_EQ(block->span.length, nullptr);
    EXPECT_EQ(block->stride, strides[key]);
    memset(pointer, (int)(size % 251U), size == 0 ? 1 : size);
    pointers.push_back(pointer);
  }
  // Arbitrary return order crosses current and older spans in each class.
  for (size_t pass = 0; pass < 7; ++pass) {
    for (size_t size = pass; size < pointers.size(); size += 7) {
      auto *pointer = static_cast<unsigned char *>(pointers[size]);
      EXPECT_EQ(pointer[0], size % 251U);
      EXPECT_EQ(pointer[size == 0 ? 0 : size - 1U], size % 251U);
      na_heap_free(&heap, pointer);
    }
  }
  const size_t sizes[] = {2049,  2176,  2177,   4095,   4096,    4097,   65535,
                          65536, 65537, 262144, 262145, 2097152, 2097153};
  pointers.clear();
  for (size_t size : sizes) {
    auto *pointer = static_cast<unsigned char *>(na_heap_alloc(&heap, size));
    ASSERT_NE(pointer, nullptr) << size;
    EXPECT_EQ((uintptr_t)pointer % 16U, 0);
    na_block *block = na_block_find(&heap.pool, pointer);
    ASSERT_NE(block, nullptr);
    EXPECT_NE(block->span.length, nullptr);
    memset(pointer, 93, size);
    pointers.push_back(pointer);
  }
  for (size_t i = 0; i < pointers.size(); ++i) {
    auto *pointer = static_cast<unsigned char *>(pointers[i]);
    EXPECT_EQ(pointer[0], 93);
    EXPECT_EQ(pointer[sizes[i] - 1U], 93);
    na_heap_free(&heap, pointer);
  }
}

TEST_F(Heap, WidePageGeometry) {
  for (size_t page = heap.pool.page; page <= 65536; page *= 2) {
    na_heap other;
    ASSERT_TRUE(na_heap_init(&other, false));
    other.pool.page =
        page; // Geometry simulation; the host still faults native pages.
    for (size_t size : {16U, 2048U, 2049U, 65536U, 65537U}) {
      auto *pointer = static_cast<unsigned char *>(na_heap_alloc(&other, size));
      ASSERT_NE(pointer, nullptr) << page << ":" << size;
      memset(pointer, 53, size);
      EXPECT_EQ(pointer[size - 1U], 53);
      na_heap_free(&other, pointer);
    }
    EXPECT_TRUE(na_heap_detach(&other));
    EXPECT_TRUE(na_heap_destroy(&other));
  }
}

TEST_F(Heap, RoutingAlternatesLivePageGeometries) {
  na_heap wide;
  ASSERT_TRUE(na_heap_init(&wide, false));
  wide.pool.page = 65536;
  na_heap *heaps[] = {&heap, &wide};
  const size_t sizes[] = {16, 2048, 2049, 65536, 65537, 2097153};
  unsigned char *pointers[2][6];
  for (size_t i = 0; i < 6; ++i) {
    for (size_t h = 0; h < 2; ++h) {
      pointers[h][i] =
          static_cast<unsigned char *>(na_heap_alloc(heaps[h], sizes[i]));
      ASSERT_NE(pointers[h][i], nullptr);
      pointers[h][i][0] = 37;
      pointers[h][i][sizes[i] - 1] = 73;
    }
  }
  // Both heaps stay registered. Consecutive queries must use the right bounds,
  // route table and shift, including nonzero page offsets and multi-root runs.
  for (size_t i = 6; i-- != 0;) {
    for (size_t h = 0; h < 2; ++h) {
      EXPECT_GE(na_heap_usable_size(heaps[h], pointers[h][i]), sizes[i]);
      EXPECT_GE(na_heap_usable_size(heaps[h], pointers[h][i]), sizes[i]);
      EXPECT_EQ(pointers[h][i][0], 37);
      EXPECT_EQ(pointers[h][i][sizes[i] - 1], 73);
      na_heap_free(heaps[h], pointers[h][i]);
    }
  }
  EXPECT_TRUE(na_heap_detach(&wide));
  EXPECT_TRUE(na_heap_destroy(&wide));
}

TEST_F(Heap, LocalReturnsAcrossOlderFixedAndVariableSpans) {
  for (size_t size : {80U, 176U, 1536U, 1792U, 2048U, 2176U, 65537U}) {
    void *pointer = na_heap_alloc(&heap, size);
    ASSERT_NE(pointer, nullptr);
    na_block *first = na_block_find(&heap.pool, pointer);
    std::vector<void *> pointers{pointer};
    // Fill past the first span regardless of the selected span geometry.
    for (uint32_t i = 0; i < first->span.capacity; ++i) {
      pointer = na_heap_alloc(&heap, size);
      ASSERT_NE(pointer, nullptr);
      pointers.push_back(pointer);
      if (na_block_find(&heap.pool, pointer) != first) {
        break;
      }
    }
    ASSERT_NE(first, na_block_find(&heap.pool, pointers.back()));
    EXPECT_NE(atomic_load(&first->owner), 0U);
    for (void *pointer : pointers) {
      na_heap_free(&heap, pointer);
    }
    // Local free updates occupancy immediately, even outside the current span.
    EXPECT_TRUE(na_block_empty(first));
    EXPECT_EQ(na_block_collect(first), 0U);
    na_heap_collect(&heap);
  }
}

TEST_F(Heap, RecycledRecordCannotOwnAnUnadoptedSpan) {
  void *pointer = na_heap_alloc(&heap, 80);
  ASSERT_NE(pointer, nullptr);
  na_block *block = na_block_find(&heap.pool, pointer);
  uintptr_t token = atomic_load(&block->owner);
  void *record = pthread_getspecific(heap.key);
  ASSERT_TRUE(na_heap_detach(&heap));
  ASSERT_EQ(atomic_load(&block->owner), 0U);
  // A separate explicit owner claims it before the heap reuses its old record.
  ASSERT_EQ(na_block_adopt(&heap.pool), block);
  void *peer = na_heap_alloc(&heap, 16);
  ASSERT_NE(peer, nullptr);
  ASSERT_EQ(pthread_getspecific(heap.key), record);
  EXPECT_EQ(atomic_load(&na_block_find(&heap.pool, peer)->owner), token);
  na_heap_free(&heap, pointer);
  EXPECT_FALSE(na_block_empty(block));
  EXPECT_EQ(na_block_collect(block), 1U);
  EXPECT_TRUE(na_block_close(block));
  na_heap_free(&heap, peer);
}

TEST_F(Heap, ReuseAcrossClassesAndHeapSwitching) {
  na_heap other;
  ASSERT_TRUE(na_heap_init(&other, false));
  na_root *root = nullptr;
  for (unsigned round = 0; round < 8; ++round) {
    for (size_t size : {16U, 128U, 2048U, 2049U, 65536U, 2097152U}) {
      void *first = na_heap_alloc(&heap, size);
      void *second = na_heap_alloc(&other, 16);
      ASSERT_NE(first, nullptr);
      ASSERT_NE(second, nullptr);
      na_block *block = na_block_find(&heap.pool, first);
      if (root == nullptr) {
        root = na_root_find(&heap.pool, block->data);
      }
      EXPECT_EQ(na_root_find(&heap.pool, block->data), root);
      EXPECT_EQ(root->next, nullptr);
      errno = ERANGE;
      na_heap_free(&heap, first); // The other heap owns the TLS cache here.
      EXPECT_EQ(errno, ERANGE);
      na_heap_free(&other, second);
    }
  }
  EXPECT_TRUE(na_heap_detach(&other));
  EXPECT_TRUE(na_heap_destroy(&other));
  EXPECT_FALSE(na_heap_destroy(&heap));
  EXPECT_EQ(errno, EBUSY);
}

TEST_F(Heap, RoutingSurvivesRetypingTrimAndRecordReuse) {
  auto *anchor = static_cast<unsigned char *>(na_heap_alloc(&heap, 2097152));
  ASSERT_NE(anchor, nullptr);
  anchor[0] = 83;
  na_root *root = na_root_find(&heap.pool, anchor);
  for (unsigned round = 0; round < 4; ++round) {
    for (size_t size : {16U, 2048U, 65536U, 2097152U}) {
      void *pointer = na_heap_alloc(&heap, size);
      ASSERT_NE(pointer, nullptr);
      EXPECT_NE(na_root_find(&heap.pool, pointer), root);
      EXPECT_GE(na_heap_usable_size(&heap, pointer), size);
      EXPECT_EQ(na_heap_usable_size(&heap, anchor), 2097152U);
      EXPECT_GE(na_heap_usable_size(&heap, pointer), size);
      na_heap_free(&heap, pointer);
      na_heap_collect(&heap);
      (void)na_pages_trim(&heap.pool);
      EXPECT_EQ(anchor[0], 83);
    }
    // Reentering a recycled record must discard its previous routing hint.
    ASSERT_TRUE(na_heap_detach(&heap));
  }
  na_heap_free(&heap, anchor);
}

struct foreign_return {
  na_heap *local, *foreign;
  void *pointer;
  std::latch returned{1}, destroyed{1};
};

static void return_to_foreign_heap(void *argument) {
  auto *work = static_cast<foreign_return *>(argument);
  auto *live = static_cast<unsigned char *>(na_heap_alloc(work->local, 80));
  EXPECT_NE(live, nullptr);
  if (live != nullptr) {
    live[79] = 53;
    EXPECT_GE(na_heap_usable_size(work->local, live), 80U);
  }
  na_heap_free(work->foreign, work->pointer);
  EXPECT_EQ(pthread_getspecific(work->foreign->key), nullptr);
  work->returned.count_down();
  work->destroyed.wait();
  // A free-only lookup must not retain the foreign heap's unmapped root.
  if (live != nullptr) {
    EXPECT_EQ(live[79], 53);
    EXPECT_GE(na_heap_usable_size(work->local, live), 80U);
    na_heap_free(work->local, live);
  }
}

TEST_F(Heap, ForeignFreeDoesNotCacheAnUnregisteredHeap) {
  na_heap foreign;
  ASSERT_TRUE(na_heap_init(&foreign, false));
  void *pointer = na_heap_alloc(&foreign, 80);
  ASSERT_NE(pointer, nullptr);
  ASSERT_TRUE(na_heap_detach(&foreign));
  foreign_return work{&heap, &foreign, pointer};
  pthread_t worker;
  ASSERT_EQ(pthread_create(&worker, nullptr, run_thread<return_to_foreign_heap>,
                           &work),
            0);
  work.returned.wait();
  EXPECT_TRUE(na_heap_destroy(&foreign));
  work.destroyed.count_down();
  EXPECT_EQ(pthread_join(worker, nullptr), 0);
}

struct handoff {
  na_heap *heap;
  _Atomic unsigned ready;
  std::latch finish{1};
  void *pointers[80];
};
typedef struct {
  handoff *work;
  unsigned index;
} participant;

static void hold(void *argument) {
  auto *part = static_cast<participant *>(argument);
  handoff *work = part->work;
  void *pointer = na_heap_alloc(work->heap, 16U + part->index * 64U);
  EXPECT_NE(pointer, nullptr);
  work->pointers[part->index] = pointer;
  if (pointer != nullptr) {
    memset(pointer, (int)part->index, 16U + part->index * 64U);
  }
  atomic_fetch_add(&work->ready, 1);
  work->finish.wait();
  if (part->index % 2U != 0) {
    pthread_exit(nullptr);
  }
}

TEST_F(Heap, AutomaticExitAndMoreThanOneRecordGroup) {
  handoff work{};
  work.heap = &heap;
  pthread_t threads[80];
  participant participants[80];
  unsigned created = 0;
  for (; created < 80; ++created) {
    participants[created] = {&work, created};
    if (pthread_create(&threads[created], nullptr, run_thread<hold>,
                       &participants[created]) != 0) {
      ADD_FAILURE() << "pthread_create";
      break;
    }
  }
  while (atomic_load(&work.ready) != created) {
  }
  for (unsigned i = 0; i < created; ++i) {
    uintptr_t token =
        atomic_load(&na_block_find(&heap.pool, work.pointers[i])->owner);
    EXPECT_NE(token, 0U);
    for (unsigned j = 0; j < i; ++j) {
      EXPECT_NE(
          token,
          atomic_load(&na_block_find(&heap.pool, work.pointers[j])->owner));
    }
  }
  work.finish.count_down();
  for (unsigned i = 0; i < created; ++i) {
    EXPECT_EQ(pthread_join(threads[i], nullptr), 0);
    auto *pointer = static_cast<unsigned char *>(work.pointers[i]);
    if (pointer != nullptr) {
      EXPECT_EQ(pointer[15U + i * 64U], i);
      EXPECT_EQ(atomic_load(&na_block_find(&heap.pool, pointer)->owner), 0U);
      na_heap_free(&heap, pointer);
    }
  }
  EXPECT_EQ(pthread_getspecific(heap.key),
            nullptr); // A free-only thread stays unregistered.
  // Quiescent destruction drains returned abandoned spans in TearDown.
}

static void one_allocation(void *argument) {
  auto *heap = static_cast<na_heap *>(argument);
  void *pointer = na_heap_alloc(heap, 16);
  ASSERT_NE(pointer, nullptr);
  na_heap_free(heap, pointer);
}

TEST_F(Heap, PausedRecordClaimDoesNotBlockPeers) {
  one_allocation(&heap);
  ASSERT_TRUE(na_heap_detach(&heap));
  atomic_store(&pause_claim, true);
  pthread_t worker;
  ASSERT_EQ(pthread_create(&worker, nullptr, run_thread<one_allocation>, &heap),
            0);
  while (!atomic_load(&entered)) {
  }
  one_allocation(&heap);
  EXPECT_TRUE(na_heap_detach(&heap));
  (void)na_pages_trim(&heap.pool);
  atomic_store(&proceed, true);
  EXPECT_EQ(pthread_join(worker, nullptr), 0);
}

static void reenter(void *argument) { one_allocation(argument); }
static void with_destructor(void *argument) {
  auto *heap = static_cast<na_heap *>(argument);
  pthread_key_t later;
  ASSERT_EQ(pthread_key_create(&later, reenter), 0);
  one_allocation(heap);
  ASSERT_EQ(pthread_setspecific(later, heap), 0);
  // The test owns this extra key and removes it after joining.
  auto *pointer =
      static_cast<pthread_key_t *>(na_heap_alloc(heap, sizeof(later)));
  ASSERT_NE(pointer, nullptr);
  *pointer = later;
  pthread_exit(pointer);
}

TEST_F(Heap, FiniteDestructorReentry) {
  pthread_t worker;
  ASSERT_EQ(
      pthread_create(&worker, nullptr, run_thread<with_destructor>, &heap), 0);
  void *result = nullptr;
  ASSERT_EQ(pthread_join(worker, &result), 0);
  ASSERT_NE(result, nullptr);
  EXPECT_EQ(pthread_key_delete(*static_cast<pthread_key_t *>(result)), 0);
  na_heap_free(&heap, result);
}

TEST_F(Heap, RollingLifetimes) {
  struct item {
    unsigned char *pointer;
    size_t size;
    unsigned char value;
  } items[128]{};
  uint32_t random = 17;
  for (unsigned step = 0; step < 20000; ++step) {
    random = random * 1664525U + 1013904223U;
    item &slot = items[(random >> 16U) % 128U];
    if (slot.pointer != nullptr) {
      EXPECT_EQ(slot.pointer[0], slot.value);
      EXPECT_EQ(slot.pointer[slot.size - 1U], slot.value);
      na_heap_free(&heap, slot.pointer);
    }
    slot.size = 1U + (random % (step % 7U == 0 ? 100000U : 8192U));
    slot.pointer =
        static_cast<unsigned char *>(na_heap_alloc(&heap, slot.size));
    ASSERT_NE(slot.pointer, nullptr);
    slot.value = (unsigned char)step;
    memset(slot.pointer, slot.value, slot.size);
    if (step % 256U == 0) {
      (void)na_pages_trim(&heap.pool);
    }
  }
  for (const item &slot : items) {
    if (slot.pointer != nullptr) {
      EXPECT_EQ(slot.pointer[slot.size - 1U], slot.value);
      na_heap_free(&heap, slot.pointer);
    }
  }
}

typedef struct {
  na_heap *heap;
  _Atomic(void *) slot;
  _Atomic bool stop;
  bool registered;
} exchange;
static void return_and_trim(void *argument) {
  auto *work = static_cast<exchange *>(argument);
  void *anchor = work->registered ? na_heap_alloc(work->heap, 16) : nullptr;
  EXPECT_EQ(anchor != nullptr, work->registered);
  while (!atomic_load(&work->stop)) {
    void *pointer = atomic_load(&work->slot);
    if (pointer != nullptr) {
      na_heap_free(work->heap, pointer);
      atomic_store(&work->slot, nullptr);
    }
    (void)na_pages_trim(&work->heap->pool);
  }
  na_heap_free(work->heap, anchor);
  EXPECT_EQ(pthread_getspecific(work->heap->key) != nullptr, work->registered);
}

TEST_F(Heap, RegisteredRemoteReturnRacesDetachAndTokenReuse) {
  exchange work{};
  work.heap = &heap;
  work.registered = true;
  pthread_t worker;
  ASSERT_EQ(
      pthread_create(&worker, nullptr, run_thread<return_and_trim>, &work), 0);
  for (unsigned step = 0; step < 1024; ++step) {
    void *pointer = na_heap_alloc(&heap, step % 2U == 0 ? 80 : 2176);
    EXPECT_NE(pointer, nullptr);
    if (pointer == nullptr) {
      break;
    }
    atomic_store(&work.slot, pointer);
    EXPECT_TRUE(na_heap_detach(&heap));
    while (atomic_load(&work.slot) != nullptr) {
    }
  }
  atomic_store(&work.stop, true);
  EXPECT_EQ(pthread_join(worker, nullptr), 0);
}

TEST_F(Heap, RemoteReturnsDuringRetypingAndTrim) {
  exchange work{};
  work.heap = &heap;
  pthread_t worker;
  ASSERT_EQ(
      pthread_create(&worker, nullptr, run_thread<return_and_trim>, &work), 0);
  for (unsigned step = 0; step < 4096; ++step) {
    size_t size = step % 2U == 0 ? 16 : 65536;
    void *pointer = na_heap_alloc(&heap, size);
    EXPECT_NE(pointer, nullptr);
    if (pointer == nullptr) {
      break;
    }
    memset(pointer, 77, size);
    atomic_store(&work.slot, pointer);
    // Allocate while the other thread can return and trim earlier spans.
    void *survivor = na_heap_alloc(&heap, 2176);
    EXPECT_NE(survivor, nullptr);
    while (atomic_load(&work.slot) != nullptr) {
    }
    na_heap_free(&heap, survivor);
  }
  atomic_store(&work.stop, true);
  EXPECT_EQ(pthread_join(worker, nullptr), 0);
}

TEST_F(Heap, DetachedLiveAllocationSurvivesBusyDestroy) {
  auto *pointer = static_cast<unsigned char *>(na_heap_alloc(&heap, 8193));
  ASSERT_NE(pointer, nullptr);
  memset(pointer, 41, 8193);
  ASSERT_TRUE(na_heap_detach(&heap));
  EXPECT_FALSE(na_heap_destroy(&heap));
  EXPECT_EQ(errno, EBUSY);
  EXPECT_EQ(pointer[8192], 41);
  // Reattach, adopt the still-live span, and return through the current hint.
  void *second = na_heap_alloc(&heap, 8193);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(na_block_find(&heap.pool, pointer),
            na_block_find(&heap.pool, second));
  na_heap_free(&heap, pointer);
  na_heap_free(&heap, second);
}

TEST_F(Heap, RefillReusesMatchingEmptySpans) {
  uint64_t *pointers[512];
  for (unsigned round = 0; round < 4096; ++round) {
    for (unsigned i = 0; i < 512; ++i) {
      pointers[i] = static_cast<uint64_t *>(na_heap_alloc(&heap, 2048));
      ASSERT_NE(pointers[i], nullptr);
      pointers[i][0] = i + 1U;
      pointers[i][255] = round + 1U;
    }
    // Check the entire live batch before any return can mask slot overlap.
    for (unsigned i = 0; i < 512; ++i) {
      EXPECT_EQ(pointers[i][0], i + 1U);
      EXPECT_EQ(pointers[i][255], round + 1U);
    }
    for (uint64_t *pointer : pointers) {
      na_heap_free(&heap, pointer);
    }
  }
  unsigned roots = 0;
  for (na_root *root = atomic_load(&heap.pool.roots); root != nullptr;
       root = root->next) {
    ++roots;
  }
  EXPECT_LE(
      roots,
      2U); // A stable 1-MiB live batch must not grow backing indefinitely.
}

TEST_F(Heap, FixedHitsKeepPeriodicCollection) {
  void *anchor = na_heap_alloc(&heap, 16);
  void *large = na_heap_alloc(&heap, 65537);
  ASSERT_NE(anchor, nullptr);
  ASSERT_NE(large, nullptr);
  na_root *root = na_root_find(&heap.pool, large);
  ASSERT_NE(root, nullptr);
  size_t page = na_root_page(root, large);
  na_block *block = atomic_load(&root->route[page]);
  ASSERT_NE(block, nullptr);
  na_heap_free(&heap, large);
  for (unsigned i = 0; i < 253; ++i) {
    void *pointer = na_heap_alloc(&heap, 16);
    ASSERT_NE(pointer, nullptr);
    na_heap_free(&heap, pointer);
  }
  // These hits never exhaust the current small span. Allocation 256 must
  // still retire the empty large span through the independent lifetime list.
  EXPECT_EQ(atomic_load(&root->route[page]), block);
  void *pointer = na_heap_alloc(&heap, 16);
  ASSERT_NE(pointer, nullptr);
  EXPECT_EQ(atomic_load(&root->route[page]), nullptr);
  na_heap_free(&heap, pointer);
  na_heap_free(&heap, anchor);
}

TEST_F(Heap, ReusableSpansSurviveCollectionAndRetyping) {
  unsigned char *pointers[128];
  for (unsigned i = 0; i < 128; ++i) {
    pointers[i] = static_cast<unsigned char *>(na_heap_alloc(&heap, 2048));
    ASSERT_NE(pointers[i], nullptr);
    memset(pointers[i], (int)i, 2048);
  }
  std::vector<void *> returned;
  for (unsigned i = 0; i < 128; i += 2) {
    returned.push_back(pointers[i]);
    na_heap_free(&heap, pointers[i]);
  }
  for (unsigned i = 0; i < 128; i += 2) {
    pointers[i] = static_cast<unsigned char *>(na_heap_alloc(&heap, 2048));
    ASSERT_NE(pointers[i], nullptr);
    auto found = std::find(returned.begin(), returned.end(), pointers[i]);
    EXPECT_NE(found, returned.end());
    if (found != returned.end()) {
      returned.erase(found);
    }
    memset(pointers[i], (int)i, 2048);
  }
  EXPECT_TRUE(returned.empty());
  for (unsigned i = 0; i < 128; ++i) {
    EXPECT_EQ(pointers[i][0], i);
    EXPECT_EQ(pointers[i][2047], i);
  }
  // Retire empty reusable spans while others still contain live allocations.
  for (unsigned i = 0; i < 128; ++i) {
    if (i < 64 || i % 2U == 0) {
      na_heap_free(&heap, pointers[i]);
      pointers[i] = nullptr;
    }
  }
  na_heap_collect(&heap);
  (void)na_pages_trim(&heap.pool);
  void *small[64];
  for (auto &pointer : small) {
    pointer = na_heap_alloc(&heap, 16);
    ASSERT_NE(pointer, nullptr);
    memset(pointer, 73, 16);
  }
  for (unsigned i = 64; i < 128; i += 2) {
    pointers[i] = static_cast<unsigned char *>(na_heap_alloc(&heap, 2048));
    ASSERT_NE(pointers[i], nullptr);
    memset(pointers[i], (int)i, 2048);
  }
  for (unsigned i = 64; i < 128; ++i) {
    EXPECT_EQ(pointers[i][0], i);
    EXPECT_EQ(pointers[i][2047], i);
    na_heap_free(&heap, pointers[i]);
  }
  for (void *pointer : small) {
    EXPECT_EQ(static_cast<unsigned char *>(pointer)[15], 73);
    na_heap_free(&heap, pointer);
  }
}

TEST_F(Heap, CollectAndRetentionPreserveLiveHints) {
  na_heap_retain(&heap, 0);
  EXPECT_EQ(pthread_getspecific(heap.key), nullptr);
  EXPECT_EQ(atomic_load(&heap.pool.roots), nullptr);
  auto *live = static_cast<unsigned char *>(na_heap_alloc(&heap, 2176));
  void *small = na_heap_alloc(&heap, 16);
  ASSERT_NE(live, nullptr);
  ASSERT_NE(small, nullptr);
  memset(live, 83, 2176);
  na_heap_free(&heap, small);
  na_heap_collect(&heap);
  EXPECT_EQ(atomic_load(&heap.pool.retained), 0U);
  EXPECT_EQ(live[2175], 83);
  void *peer = na_heap_alloc(&heap, 2176);
  ASSERT_NE(peer, nullptr);
  EXPECT_EQ(na_block_find(&heap.pool, peer), na_block_find(&heap.pool, live));
  na_heap_free(&heap, peer);
  na_heap_free(&heap, live);
  na_heap_collect(&heap);
  EXPECT_EQ(atomic_load(&heap.pool.retained), 0U);
  na_heap_retain(&heap, SIZE_MAX);
  small = na_heap_alloc(&heap, 16);
  ASSERT_NE(small, nullptr);
  size_t pages = (size_t)na_block_find(&heap.pool, small)->span.capacity * 16U /
                 heap.pool.page;
  na_heap_free(&heap, small);
  na_heap_collect(&heap);
  EXPECT_EQ(atomic_load(&heap.pool.retained), pages);
}

TEST_F(Heap, FreeOnlyCollectionDoesNotRegister) {
  pthread_t worker;
  ASSERT_EQ(
      pthread_create(&worker, nullptr, run_thread<with_destructor>, &heap), 0);
  void *result = nullptr;
  ASSERT_EQ(pthread_join(worker, &result), 0);
  ASSERT_NE(result, nullptr);
  EXPECT_EQ(pthread_key_delete(*static_cast<pthread_key_t *>(result)), 0);
  na_heap_free(&heap, result);
  na_heap_retain(&heap, 0);
  EXPECT_EQ(pthread_getspecific(heap.key), nullptr);
  EXPECT_EQ(atomic_load(&heap.pool.retained), 0U);
  for (na_root *root = atomic_load(&heap.pool.roots); root != nullptr;
       root = root->next) {
    EXPECT_EQ(atomic_load(&root->refs), 0U);
  }
}

TEST_F(Heap, CallocChecksOverflowAndZerosOnlyRequestedBytes) {
  EXPECT_EQ(na_heap_calloc(&heap, SIZE_MAX, 2), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(na_heap_calloc(&heap, SIZE_MAX / 3U + 1U, 3), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(atomic_load(&mappings), 0);
  EXPECT_EQ(pthread_getspecific(heap.key), nullptr);
  for (size_t size : {1U, 17U, 2048U, 2049U, 8193U, 65537U, 2097152U}) {
    auto *dirty = static_cast<unsigned char *>(na_heap_alloc(&heap, size));
    ASSERT_NE(dirty, nullptr);
    size_t capacity = na_heap_usable_size(&heap, dirty);
    ASSERT_GE(capacity, size);
    memset(dirty, 0xa7, capacity);
    na_heap_free(&heap, dirty);
    auto *zero = static_cast<unsigned char *>(na_heap_calloc(&heap, 1, size));
    ASSERT_EQ(zero,
              dirty); // Exercise retained dirty storage, including padding.
    std::vector<unsigned char> expected(size, 0);
    EXPECT_EQ(memcmp(zero, expected.data(), size), 0);
    for (size_t i = size; i < capacity; ++i) {
      EXPECT_EQ(zero[i], 0xa7);
    }
    na_heap_free(&heap, zero);
  }
  void *zero_count = na_heap_calloc(&heap, 0, SIZE_MAX);
  void *zero_size = na_heap_calloc(&heap, SIZE_MAX, 0);
  ASSERT_NE(zero_count, nullptr);
  ASSERT_NE(zero_size, nullptr);
  EXPECT_NE(zero_count, zero_size);
  na_heap_free(&heap, zero_count);
  na_heap_free(&heap, zero_size);
}

TEST_F(Heap, ReallocPreservesContentsAndCapacityWithoutOwnerMutation) {
  EXPECT_EQ(na_heap_usable_size(&heap, nullptr), 0U);
  void *zero = na_heap_realloc(&heap, nullptr, 0);
  ASSERT_NE(zero, nullptr);
  na_heap_free(&heap, zero);
  for (size_t size : {17U, 2048U, 2049U, 65536U, 65537U, 2097152U}) {
    void *pointer = na_heap_realloc(&heap, nullptr, size);
    ASSERT_NE(pointer, nullptr);
    size_t capacity = na_heap_usable_size(&heap, pointer);
    std::vector<unsigned char> expected(capacity, 0x5d);
    memcpy(pointer, expected.data(), capacity);
    EXPECT_EQ(na_heap_realloc(&heap, pointer, 1), pointer);
    EXPECT_EQ(na_heap_usable_size(&heap, pointer), capacity);
    EXPECT_EQ(na_heap_realloc(&heap, pointer, capacity), pointer);
    void *grown = na_heap_realloc(&heap, pointer, capacity + 1U);
    ASSERT_NE(grown, nullptr);
    EXPECT_NE(grown, pointer);
    EXPECT_GE(na_heap_usable_size(&heap, grown), capacity + 1U);
    EXPECT_EQ(memcmp(grown, expected.data(), capacity), 0);
    errno = EDOM;
    EXPECT_EQ(na_heap_realloc(&heap, grown, 0), nullptr);
    EXPECT_EQ(errno, EDOM);
  }
  errno = ERANGE;
  na_heap_free(&heap, nullptr);
  EXPECT_EQ(errno, ERANGE);
}

TEST_F(Heap, AllocationFailuresPreserveLiveData) {
  auto *pointer = static_cast<unsigned char *>(na_heap_alloc(&heap, 257));
  ASSERT_NE(pointer, nullptr);
  memset(pointer, 0x37, 257);
  EXPECT_EQ(na_heap_realloc(&heap, pointer, SIZE_MAX), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  atomic_store(&fail_map, atomic_load(&mappings) + 1);
  EXPECT_EQ(na_heap_realloc(&heap, pointer, 4U * 1024U * 1024U), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  std::vector<unsigned char> expected(257, 0x37);
  EXPECT_EQ(memcmp(pointer, expected.data(), 257), 0);
  atomic_store(&fail_map, atomic_load(&mappings) + 1);
  EXPECT_EQ(na_heap_calloc(&heap, 4U * 1024U, 1024), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  atomic_store(&fail_map, atomic_load(&mappings) + 1);
  EXPECT_EQ(
      na_heap_aligned_alloc(&heap, 4U * 1024U * 1024U, 4U * 1024U * 1024U),
      nullptr);
  EXPECT_EQ(errno, ENOMEM);
  atomic_store(&fail_map, 0);
  void *replacement = na_heap_realloc(&heap, pointer, 8193);
  ASSERT_NE(replacement, nullptr);
  EXPECT_EQ(memcmp(replacement, expected.data(), 257), 0);
  na_heap_free(&heap, replacement);
  ASSERT_TRUE(na_heap_detach(&heap));
  atomic_store(&fail_set, EAGAIN);
  EXPECT_EQ(na_heap_alloc(&heap, 16), nullptr);
  EXPECT_EQ(errno, ENOMEM); // Allocation API normalizes resource failures.
}

TEST_F(Heap, AlignmentValidationIsLazy) {
  for (size_t alignment : {0U, 3U, 24U, 4095U}) {
    EXPECT_EQ(na_heap_aligned_alloc(&heap, alignment, 0), nullptr);
    EXPECT_EQ(errno, EINVAL);
  }
  EXPECT_EQ(na_heap_aligned_alloc(&heap, (size_t)1U << 63U, 16), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(na_heap_aligned_alloc(&heap, 64, SIZE_MAX), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(atomic_load(&mappings), 0);
  EXPECT_EQ(pthread_getspecific(heap.key), nullptr);
}

TEST_F(Heap, AlignedObjectsAcrossClassesAndPageGeometries) {
  const size_t sizes[] = {0, 1, 17, 129, 1025, 2048, 2049, 4097, 65536, 65537};
  for (size_t page = heap.pool.page; page <= 65536; page *= 2) {
    na_heap other;
    ASSERT_TRUE(na_heap_init(&other, false));
    other.pool.page = page;
    std::vector<void *> pointers;
    std::vector<size_t> lengths;
    for (size_t alignment = 1; alignment <= 4U * 1024U * 1024U;
         alignment *= 2) {
      for (size_t size : sizes) {
        // Keep peers live: alignment must hold beyond a freshly opened span.
        for (unsigned peer = 0; peer < 3; ++peer) {
          void *pointer = na_heap_aligned_alloc(&other, alignment, size);
          ASSERT_NE(pointer, nullptr)
              << page << ':' << alignment << ':' << size;
          EXPECT_EQ((uintptr_t)pointer % alignment, 0U);
          EXPECT_EQ((uintptr_t)pointer % 16U, 0U);
          EXPECT_GE(na_heap_usable_size(&other, pointer),
                    size == 0 ? 1U : size);
          memset(pointer, 0x65, size == 0 ? 1U : size);
          pointers.push_back(pointer);
          lengths.push_back(size == 0 ? 1U : size);
        }
      }
    }
    for (size_t i = 0; i < pointers.size(); ++i) {
      std::vector<unsigned char> expected(lengths[i], 0x65);
      EXPECT_EQ(memcmp(pointers[i], expected.data(), lengths[i]), 0);
      na_heap_free(&other, pointers[i]);
    }
    EXPECT_TRUE(na_heap_detach(&other));
    EXPECT_TRUE(na_heap_destroy(&other));
  }
}

TEST_F(Heap, AlignedGapsRemainAvailableToOrdinaryRequests) {
  // A one-page variable span shifts the next span independently of small
  // policy.
  void *prefix = na_heap_aligned_alloc(&heap, 2U * heap.pool.page, 1);
  void *large = na_heap_alloc(&heap, 131073);
  ASSERT_NE(prefix, nullptr);
  ASSERT_NE(large, nullptr);
  na_block *block = na_block_find(&heap.pool, large);
  ASSERT_NE((uintptr_t)block->data % (2U * heap.pool.page), 0U);
  na_heap_free(&heap, large);
  void *aligned = na_heap_aligned_alloc(&heap, 2U * heap.pool.page, 1);
  ASSERT_NE(aligned, nullptr);
  EXPECT_EQ(na_block_find(&heap.pool, aligned), block);
  EXPECT_EQ(aligned, block->data + heap.pool.page);
  void *ordinary = na_heap_alloc(&heap, 65537);
  ASSERT_NE(ordinary, nullptr);
  EXPECT_EQ(na_block_find(&heap.pool, ordinary), block);
  EXPECT_EQ(ordinary, block->data + 2U * heap.pool.page);
  na_heap_free(&heap, ordinary);
  na_heap_free(&heap, aligned);
  na_heap_free(&heap, prefix);
  na_heap_collect(&heap);
  EXPECT_EQ(atomic_load(&heap.pool.roots)->next, nullptr);
}

TEST_F(Heap, AllocationAndCapacityQueriesLeavePayloadCold) {
  void *aligned = na_heap_aligned_alloc(&heap, 4U * 1024U * 1024U, 17);
  ASSERT_NE(aligned, nullptr);
  EXPECT_EQ(
      na_heap_realloc(&heap, aligned, na_heap_usable_size(&heap, aligned)),
      aligned);
  void *empty = na_heap_calloc(&heap, 0, SIZE_MAX);
  ASSERT_NE(empty, nullptr);
  na_root *root = atomic_load(&heap.pool.roots);
  ASSERT_EQ(root->next, nullptr);
  std::vector<unsigned char> resident(root->capacity);
  ASSERT_EQ(mincore(root->data, root->capacity * root->page, resident.data()),
            0);
  for (unsigned char page : resident) {
    EXPECT_EQ(page & 1U, 0U);
  }
  void *zero = na_heap_calloc(&heap, 1, 1);
  ASSERT_NE(zero, nullptr);
  ASSERT_EQ(mincore(root->data, root->capacity * root->page, resident.data()),
            0);
  size_t touched = 0;
  for (unsigned char page : resident) {
    touched += page & 1U;
  }
  EXPECT_EQ(touched, 1U);
  na_heap_free(&heap, zero);
  na_heap_free(&heap, empty);
  na_heap_free(&heap, aligned);
}

TEST_F(Heap, LargeAllocationDoesNotFaultUnusedLengthPages) {
  void *pointer = na_heap_alloc(&heap, 8192U * heap.pool.page);
  ASSERT_NE(pointer, nullptr);
  na_block *block = na_block_find(&heap.pool, pointer);
  size_t words = (block->span.capacity + 63U) / 64U;
  uintptr_t end =
      std::max((uintptr_t)(block->span.length + block->span.capacity),
               (uintptr_t)(block->span.returned + words));
  size_t bytes = na_round(end - (uintptr_t)block, heap.pool.page);
  std::vector<unsigned char> resident(bytes / heap.pool.page);
  ASSERT_EQ(mincore(block, bytes, resident.data()), 0);
  size_t touched = 0;
  for (unsigned char page : resident) {
    touched += page & 1U;
  }
  EXPECT_EQ(touched, 1U); // Two 1-KiB bitmaps and one length fit a native page.
  na_heap_free(&heap, pointer);
}

typedef struct {
  na_heap *heap;
  void *items[32];
  _Atomic bool done;
} resize_handoff;

static void resize_remote(void *argument) {
  auto *work = static_cast<resize_handoff *>(argument);
  EXPECT_EQ(pthread_getspecific(work->heap->key), nullptr);
  for (void *&pointer : work->items) {
    size_t capacity = na_heap_usable_size(work->heap, pointer);
    EXPECT_EQ(na_heap_realloc(work->heap, pointer, capacity), pointer);
    EXPECT_EQ(pthread_getspecific(work->heap->key), nullptr);
  }
  for (void *&pointer : work->items) {
    size_t capacity = na_heap_usable_size(work->heap, pointer);
    void *grown = na_heap_realloc(work->heap, pointer, capacity + 17U);
    EXPECT_NE(grown, nullptr);
    if (grown != nullptr) {
      std::vector<unsigned char> expected(capacity, 0x29);
      EXPECT_EQ(memcmp(grown, expected.data(), capacity), 0);
      pointer = grown;
    }
  }
  atomic_store(&work->done, true);
}

TEST_F(Heap, CrossThreadReallocWhileOwnerAllocatesAndCollects) {
  resize_handoff work{};
  work.heap = &heap;
  size_t size = 17;
  for (void *&pointer : work.items) {
    pointer = na_heap_aligned_alloc(&heap, 64, size);
    ASSERT_NE(pointer, nullptr);
    memset(pointer, 0x29, na_heap_usable_size(&heap, pointer));
    size = size == 17 ? 2177 : size == 2177 ? 65537 : 17;
  }
  pthread_t thread;
  ASSERT_EQ(pthread_create(&thread, nullptr, run_thread<resize_remote>, &work),
            0);
  while (!atomic_load(&work.done)) {
    void *pointer = na_heap_calloc(&heap, 1, 2177);
    EXPECT_NE(pointer, nullptr);
    na_heap_free(&heap, pointer);
    na_heap_collect(&heap);
  }
  EXPECT_EQ(pthread_join(thread, nullptr), 0);
  for (void *pointer : work.items) {
    EXPECT_EQ(static_cast<unsigned char *>(pointer)[0], 0x29);
    errno = ERANGE;
    na_heap_free(&heap, pointer);
    EXPECT_EQ(errno, ERANGE);
  }
}
