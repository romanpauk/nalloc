#include "../experiments/binding.h"
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <malloc.h>
#include <memory>
#include <new>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

struct Free {
  void operator()(unsigned char *pointer) const { free(pointer); }
};
using Allocation = std::unique_ptr<unsigned char, Free>;

// Exercise allocation before main and free after GoogleTest has shut down.
static struct Startup {
  unsigned char *pointer = static_cast<unsigned char *>(malloc(73));
  Startup() {
    if (pointer != nullptr) {
      memset(pointer, 53, 73);
    }
  }
  ~Startup() { free(pointer); }
} startup;

TEST(Malloc, StartupAndZeroSize) {
  ASSERT_NE(startup.pointer, nullptr);
  EXPECT_EQ(startup.pointer[72], 53);
  free(nullptr);
  // Zero-size allocation is intentional API coverage.
  // NOLINTNEXTLINE(clang-analyzer-optin.portability.UnixAPI)
  free(malloc(0));
  free(calloc(0, 17));
  free(realloc(nullptr, 0));
}

TEST(Malloc, SizesAlignmentAndArbitraryReturnOrder) {
  std::vector<Allocation> pointers;
  const size_t sizes[] = {1,    16,   17,    80,    129,     2048,   2049,
                          2177, 4097, 65536, 65537, 2097152, 2097153};
  for (size_t size : sizes) {
    Allocation pointer{static_cast<unsigned char *>(malloc(size))};
    ASSERT_NE(pointer, nullptr) << size;
    size_t alignment = std::min(std::bit_floor(size), alignof(max_align_t));
    EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer.get()) % alignment, 0U);
    EXPECT_GE(malloc_usable_size(pointer.get()), size);
    memset(pointer.get(), 91, size);
    pointers.push_back(std::move(pointer));
  }
  for (size_t pass = 0; pass < 3; ++pass) {
    for (size_t i = pass; i < pointers.size(); i += 3) {
      EXPECT_EQ(pointers[i].get()[sizes[i] - 1], 91);
      errno = EDOM;
      pointers[i].reset();
      EXPECT_EQ(errno, EDOM);
    }
  }
}

TEST(Malloc, ReallocPreservesContentsAndFailure) {
  Allocation pointer{static_cast<unsigned char *>(realloc(nullptr, 17))};
  ASSERT_NE(pointer, nullptr);
  memset(pointer.get(), 47, 17);
  for (size_t size : {33U, 2177U, 65537U, 2097153U, 9U}) {
    auto *next = static_cast<unsigned char *>(realloc(pointer.get(), size));
    if (next != nullptr) {
      (void)pointer.release();
      pointer.reset(next);
    }
    ASSERT_NE(next, nullptr);
    for (size_t i = 0; i < 9; ++i) {
      EXPECT_EQ(pointer.get()[i], 47);
    }
  }
  errno = 0;
  auto *failed = static_cast<unsigned char *>(realloc(pointer.get(), SIZE_MAX));
  int error = errno;
  if (failed != nullptr) {
    (void)pointer.release();
    pointer.reset(failed);
  }
  ASSERT_EQ(failed, nullptr);
  EXPECT_EQ(error, ENOMEM);
  EXPECT_EQ(pointer.get()[8], 47);
}

TEST(Malloc, CallocClearsDirtyReuseAndChecksOverflow) {
  for (size_t size : {16U, 2177U, 65537U, 2097153U}) {
    for (int repeat = 0; repeat < 3; ++repeat) {
      Allocation pointer{static_cast<unsigned char *>(calloc(size, 1))};
      ASSERT_NE(pointer, nullptr);
      for (size_t i = 0; i < size; ++i) {
        ASSERT_EQ(pointer.get()[i], 0) << i;
      }
      memset(pointer.get(), 137, size);
    }
  }
  errno = 0;
  Allocation failed{static_cast<unsigned char *>(calloc(SIZE_MAX / 2 + 1, 2))};
  int error = errno;
  EXPECT_EQ(failed, nullptr);
  EXPECT_EQ(error, ENOMEM);
}

TEST(Malloc, AlignedFamilyUsesTheSameHeap) {
  for (size_t alignment = sizeof(void *); alignment <= 4194304;
       alignment *= 2) {
    void *pointer = aligned_alloc(alignment, alignment);
    ASSERT_NE(pointer, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer) % alignment, 0U);
    memset(pointer, 29, alignment);
    free(pointer);
    pointer = nullptr;
    errno = EDOM;
    ASSERT_EQ(posix_memalign(&pointer, alignment, 17), 0);
    EXPECT_EQ(errno, EDOM);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer) % alignment, 0U);
    memset(pointer, 29, 17);
    free(pointer);
  }
  void *pointer = startup.pointer;
  errno = EDOM;
  EXPECT_EQ(posix_memalign(&pointer, 3, 17), EINVAL);
  EXPECT_EQ(pointer, startup.pointer);
  EXPECT_EQ(errno, EDOM);
  EXPECT_EQ(posix_memalign(&pointer, 64, SIZE_MAX), ENOMEM);
  EXPECT_EQ(pointer, startup.pointer);
}

TEST(Malloc, LegacyAlignment) {
  // Some libraries omit pvalloc. Do not pass a foreign libc object to their
  // malloc_usable_size/free; report the incomplete replacement explicitly.
  Dl_info provider{}, actual{};
  ASSERT_NE(dladdr(dlsym(RTLD_DEFAULT, "malloc"), &provider), 0);
  for (const char *name :
       {"memalign", "valloc", "pvalloc", "malloc_usable_size"}) {
    ASSERT_NE(dladdr(dlsym(RTLD_DEFAULT, name), &actual), 0);
    ASSERT_EQ(actual.dli_fbase, provider.dli_fbase) << name;
  }
  auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  for (void *pointer : {memalign(256, 17), valloc(17), pvalloc(17)}) {
    ASSERT_NE(pointer, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer) % 256U, 0U);
    memset(pointer, 19, 17);
    free(pointer);
  }
  void *pointer = pvalloc(17);
  ASSERT_NE(pointer, nullptr);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer) % page, 0U);
  EXPECT_GE(malloc_usable_size(pointer), page);
  free(pointer);
  free(pvalloc(0));
}

TEST(Malloc, CrossThreadResizeAndReturnAfterOwnerExit) {
  std::array<Allocation, 512> pointers;
  std::thread producer([&] {
    for (size_t i = 0; i < pointers.size(); ++i) {
      pointers[i].reset(static_cast<unsigned char *>(malloc(i + 1)));
      ASSERT_NE(pointers[i], nullptr);
      memset(pointers[i].get(), 79, i + 1);
    }
  });
  producer.join();
  std::vector<std::thread> workers;
  for (size_t worker = 0; worker < 8; ++worker) {
    workers.emplace_back([&, worker] {
      for (size_t i = worker; i < pointers.size(); i += 8) {
        auto *pointer =
            static_cast<unsigned char *>(realloc(pointers[i].get(), 8193));
        if (pointer != nullptr) {
          (void)pointers[i].release();
          pointers[i].reset(pointer);
        }
        ASSERT_NE(pointer, nullptr);
        EXPECT_EQ(pointer[i], 79);
        pointers[i].reset();
      }
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }
}

static void destroy_value(void *value) {
  free(value);
  void *pointer = calloc(1, 2177);
  EXPECT_NE(pointer, nullptr);
  free(pointer);
}

TEST(Malloc, ThreadChurnAndTsdDestructorAllocation) {
  std::array<pthread_key_t, 64> keys{};
  for (auto &key : keys) {
    ASSERT_EQ(pthread_key_create(&key, destroy_value), 0);
  }
  for (int repeat = 0; repeat < 32; ++repeat) {
    std::thread worker([&] {
      for (auto key : keys) {
        Allocation pointer{static_cast<unsigned char *>(malloc(73))};
        ASSERT_NE(pointer, nullptr);
        int error = pthread_setspecific(key, pointer.get());
        if (error == 0) {
          (void)pointer.release(); // Owned by the TSD destructor.
        }
        ASSERT_EQ(error, 0);
      }
    });
    worker.join();
  }
  for (auto key : keys) {
    EXPECT_EQ(pthread_key_delete(key), 0);
  }
}

TEST(Malloc, CxxNewAndDeleteShareTheHeapAndFailNormally) {
  // Scalar and array forms, sized and unsized delete, with memory that malloc
  // and free can also handle.
  int *scalar = new int(7);
  unsigned char *array = new unsigned char[300];
  memset(array, 0x5c, 300);
  EXPECT_EQ(*scalar, 7);
  EXPECT_GE(malloc_usable_size(array), 300U);
  delete scalar;
  delete[] array;
  void *raw = malloc(50);
  // Deliberate: operator delete frees what malloc returned.
  // NOLINTNEXTLINE(clang-analyzer-unix.MismatchedDeallocator)
  ::operator delete(raw);
  std::unique_ptr<int[]> owned(new int[1000]);
  owned.reset();
  ::operator delete[](::operator new[](24), size_t(24));
  ::operator delete(::operator new(24), size_t(24));
  // A failing new runs libstdc++'s path: the exception, or null for nothrow.
  volatile size_t huge = size_t(1) << 50;
  EXPECT_THROW((void)new char[huge], std::bad_alloc);
  EXPECT_EQ(new (std::nothrow) char[huge], nullptr);
  // The heap is usable afterwards.
  std::vector<std::unique_ptr<std::string>> strings;
  for (int i = 0; i < 1000; ++i) {
    strings.push_back(std::make_unique<std::string>(40, 'x'));
  }
}

int main(int argc, char **argv) {
  if (allocation_provider() == nullptr) {
    return 1;
  }
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
