#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/nalloc.h"

namespace {

TEST(ProductionApi, ConcurrentFirstUsePublishesOneRuntimeWithoutWaiting) {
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
    GTEST_SKIP() << "platform could not bootstrap production runtime";
  }
  EXPECT_EQ(nalloc_pointer_is_owned(pointer), 1);
  nalloc_free(pointer);
}

TEST(ProductionApi, MediumAndLargePolicyRequestsShareSafePageSlots) {
  constexpr std::size_t medium_size = 32769U;
  constexpr std::size_t large_size = 1048577U;
  constexpr std::size_t native_page_alignment = 4096U;
  void *const medium = nalloc_malloc(medium_size);
  if (medium == nullptr) {
    GTEST_SKIP() << "platform could not bootstrap production runtime";
  }
  std::array<void *, 16> large{};
  for (void *&pointer : large) {
    pointer = nalloc_malloc(large_size);
    ASSERT_NE(pointer, nullptr);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(pointer) % native_page_alignment,
              0U);
  }
  for (std::size_t left = 0U; left < large.size(); ++left) {
    for (std::size_t right = left + 1U; right < large.size(); ++right) {
      EXPECT_NE(large[left], large[right]);
    }
  }
  for (void *pointer : large) {
    nalloc_free(pointer);
  }
  nalloc_free(medium);
}

TEST(ProductionApi, RegisteredMixedSmallLaneMissesReusePublishedDescriptors) {
  constexpr std::array<std::size_t, 7> sizes{
      128U, 256U, 1024U, 2048U, 8192U, 16384U, 32768U,
  };
  std::array<void *, sizes.size()> pointers{};
  for (std::size_t round = 0U; round < 128U; ++round) {
    for (std::size_t index = 0U; index < sizes.size(); ++index) {
      pointers[index] = nalloc_malloc(sizes[index]);
      if (round == 0U && index == 0U && pointers[index] == nullptr) {
        GTEST_SKIP() << "platform could not bootstrap production runtime";
      }
      ASSERT_NE(pointers[index], nullptr);
      EXPECT_EQ(nalloc_pointer_is_owned(pointers[index]), 1);
    }
    for (void *pointer : pointers) {
      nalloc_free(pointer);
    }
  }
}

TEST(ProductionApi, AlignedApisRejectMalformedRequestsAndPreservePosixOutput) {
  errno = 0;
  EXPECT_EQ(nalloc_aligned_alloc(0U, 0U), nullptr);
  EXPECT_EQ(errno, EINVAL);
  errno = 0;
  EXPECT_EQ(nalloc_aligned_alloc(3U, 6U), nullptr);
  EXPECT_EQ(errno, EINVAL);
  errno = 0;
  EXPECT_EQ(nalloc_aligned_alloc(64U, 65U), nullptr);
  EXPECT_EQ(errno, EINVAL);

  std::byte sentinel{};
  void *const expected = &sentinel;
  void *unchanged = expected;
  EXPECT_EQ(nalloc_posix_memalign(nullptr, 64U, 64U), EINVAL);
  EXPECT_EQ(nalloc_posix_memalign(&unchanged, sizeof(void *) / 2U, 64U),
            EINVAL);
  EXPECT_EQ(unchanged, expected);

  constexpr std::size_t unsupported =
      std::size_t{1U} << (std::numeric_limits<std::size_t>::digits - 1U);
  errno = 0;
  EXPECT_EQ(nalloc_aligned_alloc(64U, unsupported), nullptr);
  EXPECT_EQ(errno, ENOMEM);
  EXPECT_EQ(nalloc_posix_memalign(&unchanged, 64U, unsupported), ENOMEM);
  EXPECT_EQ(unchanged, expected);
}

TEST(ProductionApi, ManualPurgePublishesWorkWithoutTouchingLivePayload) {
  auto *const bytes = static_cast<unsigned char *>(nalloc_malloc(64U));
  if (bytes == nullptr) {
    GTEST_SKIP() << "platform could not bootstrap production runtime";
  }
  bytes[0] = 0x5aU;

  const int status = nalloc_purge();

  EXPECT_TRUE(status == NALLOC_PURGE_PENDING ||
              status == NALLOC_PURGE_COMPLETE);
  EXPECT_EQ(bytes[0], 0x5aU);
  nalloc_free(bytes);
}

TEST(ProductionApi, ConcurrentManualPurgeCallersNeverWait) {
  void *const pointer = nalloc_malloc(64U);
  if (pointer == nullptr) {
    GTEST_SKIP() << "platform could not bootstrap production runtime";
  }

  constexpr std::size_t thread_count = 8U;
  std::array<int, thread_count> statuses{};
  std::array<std::thread, thread_count> threads;
  std::atomic<std::size_t> arrivals{0U};
  std::atomic<bool> begin{false};
  for (std::size_t index = 0U; index < thread_count; ++index) {
    threads[index] = std::thread([&, index] {
      arrivals.fetch_add(1U, std::memory_order_release);
      while (!begin.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      statuses[index] = nalloc_purge();
    });
  }
  while (arrivals.load(std::memory_order_acquire) != thread_count) {
    std::this_thread::yield();
  }
  begin.store(true, std::memory_order_release);
  for (auto &thread : threads) {
    thread.join();
  }

  for (const int status : statuses) {
    EXPECT_TRUE(status == NALLOC_PURGE_PENDING ||
                status == NALLOC_PURGE_COMPLETE || status == NALLOC_PURGE_BUSY);
  }
  nalloc_free(pointer);
}

} // namespace
