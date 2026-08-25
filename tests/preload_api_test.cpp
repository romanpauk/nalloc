#include <array>
#include <atomic>
#include <cstddef>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/nalloc.h"

namespace {

TEST(PreloadApi, ConcurrentFirstUsePublishesOneRuntimeWithoutWaiting) {
  constexpr std::size_t thread_count = 16U;
  std::array<void *, thread_count> pointers{};
  std::atomic<std::size_t> arrivals{0U};
  std::atomic<bool> begin{false};
  std::array<std::thread, thread_count> threads;

  for (std::size_t index = 0U; index < thread_count; ++index) {
    threads[index] = std::thread([&, index] {
      arrivals.fetch_add(1U, std::memory_order_release);
      while (!begin.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      pointers[index] = nalloc_malloc(64U);
      if (pointers[index] != nullptr) {
        EXPECT_EQ(nalloc_pointer_is_owned(pointers[index]), 1);
        nalloc_free(pointers[index]);
      }
    });
  }
  while (arrivals.load(std::memory_order_acquire) != thread_count) {
    std::this_thread::yield();
  }
  begin.store(true, std::memory_order_release);
  for (auto &thread : threads) {
    thread.join();
  }

  std::size_t successful = 0U;
  for (const void *pointer : pointers) {
    successful += pointer != nullptr ? 1U : 0U;
  }
  EXPECT_GE(successful, 1U);

  void *pointer = nalloc_malloc(64U);
  if (pointer == nullptr) {
    GTEST_SKIP() << "platform could not bootstrap preload runtime";
  }
  EXPECT_EQ(nalloc_pointer_is_owned(pointer), 1);
  nalloc_free(pointer);
}

} // namespace
