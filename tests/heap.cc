#include "support.h"
#include <latch>
#include <vector>

#include <errno.h>
#include <pthread.h>
#include <string.h>

static _Atomic int fail_key, fail_set, fail_map, mappings;
static _Atomic bool pause_claim, entered, proceed;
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
    ASSERT_TRUE(na_heap_init(&heap, false));
  }
  void TearDown() override {
    EXPECT_TRUE(na_heap_detach(&heap));
    EXPECT_TRUE(na_heap_destroy(&heap));
  }
};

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
  std::vector<void *> pointers;
  for (size_t size = 0; size <= 2048; ++size) {
    auto *pointer = static_cast<unsigned char *>(na_heap_alloc(&heap, size));
    ASSERT_NE(pointer, nullptr) << size;
    EXPECT_EQ((uintptr_t)pointer % 16U, 0);
    na_block *block = na_block_find(&heap.pool, pointer);
    ASSERT_NE(block, nullptr);
    EXPECT_EQ(block->span.length, nullptr);
    EXPECT_GE(block->stride, size);
    EXPECT_LE(block->stride, size < 128 ? size + 15U + (size == 0 ? 1U : 0U)
                                        : size + size / 4U);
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
        root = block->root;
      }
      EXPECT_EQ(block->root, root);
      EXPECT_EQ(root->next, nullptr);
      na_heap_free(&heap, first);
      na_heap_free(&other, second);
    }
  }
  EXPECT_TRUE(na_heap_detach(&other));
  EXPECT_TRUE(na_heap_destroy(&other));
  EXPECT_FALSE(na_heap_destroy(&heap));
  EXPECT_EQ(errno, EBUSY);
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
  work.finish.count_down();
  for (unsigned i = 0; i < created; ++i) {
    EXPECT_EQ(pthread_join(threads[i], nullptr), 0);
    auto *pointer = static_cast<unsigned char *>(work.pointers[i]);
    if (pointer != nullptr) {
      EXPECT_EQ(pointer[15U + i * 64U], i);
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
} exchange;
static void return_and_trim(void *argument) {
  auto *work = static_cast<exchange *>(argument);
  while (!atomic_load(&work->stop)) {
    void *pointer = atomic_load(&work->slot);
    if (pointer != nullptr) {
      na_heap_free(work->heap, pointer);
      atomic_store(&work->slot, nullptr);
    }
    (void)na_pages_trim(&work->heap->pool);
  }
  EXPECT_EQ(pthread_getspecific(work->heap->key), nullptr);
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
  void *pointers[512];
  for (unsigned round = 0; round < 4096; ++round) {
    for (void *&pointer : pointers) {
      pointer = na_heap_alloc(&heap, 2048);
      ASSERT_NE(pointer, nullptr);
    }
    for (void *pointer : pointers) {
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
  na_heap_free(&heap, small);
  na_heap_collect(&heap);
  EXPECT_EQ(atomic_load(&heap.pool.retained), 1U);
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
