#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "experiments/bitmaps/bitmap_model.h"

namespace {

unsigned int trailing_zeroes(std::uint64_t value) {
  unsigned int result = 0;
  while ((value & 1U) == 0U) {
    value >>= 1U;
    ++result;
  }
  return result;
}

TEST(BitmapModel, SeparatesOwnerAndRemoteCacheLines) {
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(0U);
  ASSERT_NE(context, nullptr);
  ASSERT_TRUE(nalloc_bitmap_reset(context, 256U, true));

  const std::uintptr_t local = nalloc_bitmap_local_address(context);
  const std::uintptr_t packed =
      nalloc_bitmap_remote_address(context, NALLOC_REMOTE_BITMAP_PACKED, 0U);
  const std::uintptr_t packed_last =
      nalloc_bitmap_remote_address(context, NALLOC_REMOTE_BITMAP_PACKED, 3U);
  const std::uintptr_t split =
      nalloc_bitmap_remote_address(context, NALLOC_REMOTE_BITMAP_SPLIT, 0U);

  EXPECT_EQ(nalloc_bitmap_local_record_size(), 64U);
  EXPECT_EQ(nalloc_bitmap_packed_remote_record_size(), 64U);
  EXPECT_EQ(nalloc_bitmap_split_remote_record_size(), 256U);
  EXPECT_EQ(nalloc_bitmap_context_size(), 384U);
  EXPECT_EQ(local % NALLOC_BITMAP_CACHE_LINE_BYTES, 0U);
  EXPECT_EQ(packed % NALLOC_BITMAP_CACHE_LINE_BYTES, 0U);
  EXPECT_EQ(split % NALLOC_BITMAP_CACHE_LINE_BYTES, 0U);
  EXPECT_EQ(packed - local, NALLOC_BITMAP_CACHE_LINE_BYTES);
  EXPECT_LT(packed_last - packed, NALLOC_BITMAP_CACHE_LINE_BYTES);
  for (std::uint8_t word = 1; word < NALLOC_BITMAP_MAX_WORDS; ++word) {
    EXPECT_EQ(nalloc_bitmap_remote_address(context, NALLOC_REMOTE_BITMAP_SPLIT,
                                           word) -
                  split,
              word * NALLOC_BITMAP_CACHE_LINE_BYTES);
  }
  EXPECT_TRUE(nalloc_bitmap_atomics_are_lock_free());
}

TEST(BitmapModel, AllocatesAndReturnsEveryValidSlot) {
  constexpr std::array<std::uint16_t, 12> slot_counts{
      1, 63, 64, 65, 127, 128, 129, 191, 192, 193, 255, 256,
  };
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(1U);
  ASSERT_NE(context, nullptr);

  for (const std::uint16_t slot_count : slot_counts) {
    ASSERT_TRUE(nalloc_bitmap_reset(context, slot_count, true));
    EXPECT_EQ(nalloc_bitmap_local_available(context), slot_count);
    for (std::uint16_t expected = 0; expected < slot_count; ++expected) {
      std::uint16_t slot = UINT16_MAX;
      ASSERT_TRUE(nalloc_bitmap_local_allocate(context, &slot));
      EXPECT_EQ(slot, expected);
    }
    std::uint16_t exhausted_slot = 0;
    EXPECT_FALSE(nalloc_bitmap_local_allocate(context, &exhausted_slot));
    EXPECT_EQ(nalloc_bitmap_local_available(context), 0U);

    for (std::uint16_t slot = slot_count; slot > 0U; --slot) {
      const auto returned_slot = static_cast<std::uint16_t>(slot - 1U);
      EXPECT_TRUE(nalloc_bitmap_local_free(context, returned_slot));
      EXPECT_FALSE(nalloc_bitmap_local_free(context, returned_slot));
    }
    EXPECT_EQ(nalloc_bitmap_local_available(context), slot_count);
  }
}

TEST(BitmapModel, RemoteDuplicateIsDetectedWithoutTouchingLocalState) {
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(2U);
  ASSERT_NE(context, nullptr);
  ASSERT_TRUE(nalloc_bitmap_reset(context, 128U, false));

  EXPECT_TRUE(
      nalloc_bitmap_remote_return(context, 73U, NALLOC_REMOTE_BITMAP_PACKED));
  EXPECT_FALSE(
      nalloc_bitmap_remote_return(context, 73U, NALLOC_REMOTE_BITMAP_PACKED));
  EXPECT_EQ(nalloc_bitmap_local_available(context), 0U);
  EXPECT_EQ(nalloc_bitmap_remote_pending(context, NALLOC_REMOTE_BITMAP_PACKED),
            1U);

  nalloc_bitmap_drain_result first{};
  ASSERT_TRUE(
      nalloc_bitmap_drain(context, NALLOC_REMOTE_BITMAP_PACKED, &first));
  EXPECT_EQ(first.returned_count, 1U);
  EXPECT_FALSE(first.overlap_with_local);
  EXPECT_EQ(nalloc_bitmap_local_available(context), 1U);

  EXPECT_TRUE(
      nalloc_bitmap_remote_return(context, 73U, NALLOC_REMOTE_BITMAP_PACKED));
  nalloc_bitmap_drain_result second{};
  ASSERT_TRUE(
      nalloc_bitmap_drain(context, NALLOC_REMOTE_BITMAP_PACKED, &second));
  EXPECT_TRUE(second.overlap_with_local);
}

TEST(BitmapModel, LayoutSpecializedFastPathsReturnSlots) {
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(2U);
  ASSERT_NE(context, nullptr);
  ASSERT_TRUE(nalloc_bitmap_reset(context, 128U, false));

  nalloc_bitmap_remote_return_packed_fast(context, 1U);
  nalloc_bitmap_remote_return_packed_fast(context, 65U);
  nalloc_bitmap_drain_packed_fast(context);
  EXPECT_EQ(nalloc_bitmap_local_available(context), 2U);

  ASSERT_TRUE(nalloc_bitmap_reset(context, 128U, false));
  nalloc_bitmap_remote_return_split_fast(context, 1U);
  nalloc_bitmap_remote_return_split_fast(context, 65U);
  nalloc_bitmap_drain_split_fast(context);
  EXPECT_EQ(nalloc_bitmap_local_available(context), 2U);
}

TEST(BitmapModel, RemoteReturnsAreNotLostWhileOwnerDrains) {
  constexpr std::size_t producer_count = 4;
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(3U);
  ASSERT_NE(context, nullptr);
  ASSERT_TRUE(nalloc_bitmap_reset(context, 256U, false));

  std::array<std::uint32_t, NALLOC_BITMAP_MAX_SLOTS> publication{};
  std::array<std::thread, producer_count> producers;
  std::atomic<bool> start{false};
  std::atomic<std::size_t> finished{0};
  std::atomic<std::size_t> failures{0};

  for (std::size_t producer = 0; producer < producer_count; ++producer) {
    producers[producer] = std::thread([&, producer] {
      while (!start.load(std::memory_order_acquire)) {
      }
      for (std::size_t slot = producer; slot < publication.size();
           slot += producer_count) {
        publication[slot] = static_cast<std::uint32_t>(slot + 1U);
        if (!nalloc_bitmap_remote_return(context,
                                         static_cast<std::uint16_t>(slot),
                                         NALLOC_REMOTE_BITMAP_PACKED)) {
          failures.fetch_add(1U, std::memory_order_relaxed);
        }
      }
      finished.fetch_add(1U, std::memory_order_release);
    });
  }

  start.store(true, std::memory_order_release);
  std::uint32_t returned = 0;
  while (finished.load(std::memory_order_acquire) != producer_count) {
    nalloc_bitmap_drain_result drain{};
    const bool drained =
        nalloc_bitmap_drain(context, NALLOC_REMOTE_BITMAP_PACKED, &drain);
    EXPECT_TRUE(drained);
    if (!drained) {
      failures.fetch_add(1U, std::memory_order_relaxed);
      break;
    }
    returned += drain.returned_count;
    for (std::size_t word = 0; word < NALLOC_BITMAP_MAX_WORDS; ++word) {
      std::uint64_t bits = drain.words[word];
      while (bits != 0U) {
        const unsigned int bit = trailing_zeroes(bits);
        const std::size_t slot = word * NALLOC_BITMAP_WORD_BITS + bit;
        EXPECT_EQ(publication[slot], slot + 1U);
        bits &= bits - 1U;
      }
    }
  }
  for (auto &producer : producers) {
    producer.join();
  }
  nalloc_bitmap_drain_result final_drain{};
  ASSERT_TRUE(
      nalloc_bitmap_drain(context, NALLOC_REMOTE_BITMAP_PACKED, &final_drain));
  returned += final_drain.returned_count;

  EXPECT_EQ(failures.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(returned, NALLOC_BITMAP_MAX_SLOTS);
  EXPECT_EQ(nalloc_bitmap_local_available(context), NALLOC_BITMAP_MAX_SLOTS);
  EXPECT_EQ(nalloc_bitmap_remote_pending(context, NALLOC_REMOTE_BITMAP_PACKED),
            0U);
}

TEST(BitmapModel, RejectsInvalidInputs) {
  EXPECT_EQ(nalloc_bitmap_context_get(NALLOC_BITMAP_CONTEXT_COUNT), nullptr);
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(4U);
  ASSERT_NE(context, nullptr);
  EXPECT_FALSE(nalloc_bitmap_reset(context, 0U, true));
  EXPECT_FALSE(nalloc_bitmap_reset(context, 257U, true));
  ASSERT_TRUE(nalloc_bitmap_reset(context, 64U, false));
  EXPECT_FALSE(nalloc_bitmap_local_free(context, 64U));
  EXPECT_FALSE(
      nalloc_bitmap_remote_return(context, 256U, NALLOC_REMOTE_BITMAP_PACKED));
}

} // namespace
