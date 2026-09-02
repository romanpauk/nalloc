#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/bitmap.h"
#include "test-support/bitmap_records.h"

namespace {

TEST(Bitmap, BitPrimitivesCoverBoundaries) {
  EXPECT_EQ(nalloc_u64_low_bits(0U), 0U);
  EXPECT_EQ(nalloc_u64_low_bits(1U), 1U);
  EXPECT_EQ(nalloc_u64_low_bits(63U), UINT64_MAX >> 1U);
  EXPECT_EQ(nalloc_u64_low_bits(64U), UINT64_MAX);
  EXPECT_EQ(nalloc_u64_low_bits(65U), UINT64_MAX);

  EXPECT_EQ(nalloc_u64_trailing_zeroes(UINT64_C(1)), 0U);
  EXPECT_EQ(nalloc_u64_trailing_zeroes(UINT64_C(1) << 63U), 63U);
  EXPECT_EQ(nalloc_u64_population_count(UINT64_C(0)), 0U);
  EXPECT_EQ(nalloc_u64_population_count(UINT64_MAX), 64U);
}

TEST(Bitmap, WordGeometryCoversEverySupportedSlotCount) {
  for (std::uint16_t slot_count = 1U; slot_count <= NALLOC_BITMAP_MAX_SLOTS;
       ++slot_count) {
    const std::uint8_t expected_words = static_cast<std::uint8_t>(
        (slot_count + NALLOC_BITMAP_WORD_BITS - 1U) / NALLOC_BITMAP_WORD_BITS);
    EXPECT_EQ(nalloc_bitmap_word_count(slot_count), expected_words);

    unsigned int valid_slots = 0U;
    for (std::uint8_t word = 0U; word < NALLOC_BITMAP_MAX_WORDS; ++word) {
      const std::uint64_t valid = nalloc_bitmap_valid_word(slot_count, word);
      valid_slots += nalloc_u64_population_count(valid);
      if (word >= expected_words) {
        EXPECT_EQ(valid, 0U);
      }
    }
    EXPECT_EQ(valid_slots, slot_count);
  }
}

TEST(Bitmap, RecordsAreSeparateCacheLineUnits) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(0U, 256U, true));
  nalloc_local_bitmap *local = nalloc_test_local_bitmap(0U);
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(0U);
  ASSERT_NE(local, nullptr);
  ASSERT_NE(remote, nullptr);
  const auto local_address = reinterpret_cast<std::uintptr_t>(local);
  const auto remote_address = reinterpret_cast<std::uintptr_t>(remote);
  EXPECT_EQ(sizeof(nalloc_local_bitmap), NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(alignof(nalloc_local_bitmap), NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(local_address % NALLOC_CACHE_LINE_BYTES, 0U);
  EXPECT_EQ(remote_address % NALLOC_CACHE_LINE_BYTES, 0U);
  EXPECT_EQ(remote_address - local_address, NALLOC_CACHE_LINE_BYTES);
  EXPECT_TRUE(nalloc_remote_bitmap_atomics_are_lock_free(remote));
}

TEST(Bitmap, AllocatesAndReturnsEveryValidSlot) {
  constexpr std::array<std::uint16_t, 12> slot_counts{
      1, 63, 64, 65, 127, 128, 129, 191, 192, 193, 255, 256,
  };
  for (const std::uint16_t slot_count : slot_counts) {
    nalloc_local_bitmap bitmap{};
    ASSERT_TRUE(nalloc_local_bitmap_initialize(&bitmap, slot_count, true));
    ASSERT_TRUE(nalloc_local_bitmap_is_canonical(&bitmap));
    EXPECT_EQ(nalloc_local_bitmap_available_if_valid(&bitmap), slot_count);

    for (std::uint16_t expected = 0U; expected < slot_count; ++expected) {
      nalloc_slot_id slot = nalloc_slot_id_invalid();
      ASSERT_TRUE(nalloc_local_bitmap_allocate(&bitmap, &slot));
      EXPECT_EQ(slot.value, expected);
      ASSERT_TRUE(nalloc_local_bitmap_is_canonical(&bitmap));
    }
    nalloc_slot_id exhausted = nalloc_slot_id_invalid();
    EXPECT_FALSE(nalloc_local_bitmap_allocate(&bitmap, &exhausted));
    EXPECT_EQ(nalloc_local_bitmap_available_if_valid(&bitmap), 0U);

    for (std::uint16_t slot = slot_count; slot > 0U; --slot) {
      const nalloc_slot_id returned =
          nalloc_slot_id_make(static_cast<std::uint16_t>(slot - 1U));
      EXPECT_TRUE(nalloc_local_bitmap_try_return(&bitmap, returned));
      EXPECT_FALSE(nalloc_local_bitmap_try_return(&bitmap, returned));
    }
    EXPECT_EQ(nalloc_local_bitmap_available_if_valid(&bitmap), slot_count);
    EXPECT_TRUE(nalloc_local_bitmap_is_canonical(&bitmap));
  }
}

TEST(Bitmap, DirectLocalPathMaintainsSummaryTransitions) {
  nalloc_local_bitmap bitmap{};
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&bitmap, 65U, true));
  for (std::uint16_t expected = 0U; expected < 65U; ++expected) {
    nalloc_slot_id slot = nalloc_slot_id_invalid();
    ASSERT_TRUE(nalloc_local_bitmap_allocate(&bitmap, &slot));
    EXPECT_EQ(slot.value, expected);
  }
  EXPECT_EQ(bitmap.nonempty_word_mask, 0U);

  nalloc_local_bitmap_return(&bitmap, nalloc_slot_id_make(64U));
  EXPECT_EQ(bitmap.cached_count, 1U);
  EXPECT_EQ(bitmap.nonempty_word_mask, 0U);
  nalloc_slot_id slot = nalloc_slot_id_invalid();
  ASSERT_TRUE(nalloc_local_bitmap_take_slot(&bitmap, &slot));
  EXPECT_EQ(slot.value, 64U);
  EXPECT_EQ(bitmap.cached_count, 0U);
  EXPECT_EQ(bitmap.nonempty_word_mask, 0U);
}

TEST(Bitmap, MatchesDeterministicRandomAvailabilityModel) {
  constexpr std::uint16_t slot_count = 197U;
  constexpr std::size_t operation_count = 100000U;
  nalloc_local_bitmap bitmap{};
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&bitmap, slot_count, true));
  std::array<bool, slot_count> available{};
  available.fill(true);
  std::uint32_t random_state = UINT32_C(0x9e3779b9);

  for (std::size_t operation = 0U; operation < operation_count; ++operation) {
    random_state ^= random_state << 13U;
    random_state ^= random_state >> 17U;
    random_state ^= random_state << 5U;
    const std::uint16_t candidate =
        static_cast<std::uint16_t>(random_state % slot_count);

    if (available[candidate]) {
      nalloc_slot_id allocated = nalloc_slot_id_invalid();
      ASSERT_TRUE(nalloc_local_bitmap_allocate(&bitmap, &allocated));
      ASSERT_LT(allocated.value, slot_count);
      EXPECT_TRUE(available[allocated.value]);
      available[allocated.value] = false;
    } else {
      ASSERT_TRUE(nalloc_local_bitmap_try_return(
          &bitmap, nalloc_slot_id_make(candidate)));
      available[candidate] = true;
    }
    ASSERT_TRUE(nalloc_local_bitmap_is_canonical(&bitmap));
    EXPECT_EQ(nalloc_local_bitmap_available_if_valid(&bitmap),
              std::count(available.begin(), available.end(), true));
  }
}

TEST(Bitmap, ContiguousSlotsAreConsumedWithoutRepeatedRefill) {
  nalloc_local_bitmap bitmap{};
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&bitmap, 130U, true));
  nalloc_slot_id unchanged = nalloc_slot_id_make(717U);
  EXPECT_FALSE(nalloc_local_bitmap_take_slot(&bitmap, &unchanged));
  EXPECT_EQ(unchanged.value, 717U);

  for (std::uint16_t expected = 0U; expected < NALLOC_BITMAP_WORD_BITS;
       ++expected) {
    nalloc_slot_id allocated = nalloc_slot_id_invalid();
    if (expected == 0U) {
      ASSERT_TRUE(nalloc_local_bitmap_allocate(&bitmap, &allocated));
    } else {
      ASSERT_TRUE(nalloc_local_bitmap_take_slot(&bitmap, &allocated));
    }
    EXPECT_EQ(allocated.value, expected);
  }
  EXPECT_EQ(bitmap.cached_count, 0U);
  EXPECT_EQ(bitmap.contiguous_slot_count, 0U);
  EXPECT_FALSE(nalloc_local_bitmap_take_slot(&bitmap, &unchanged));

  nalloc_local_bitmap_return(&bitmap, nalloc_slot_id_make(0U));
  EXPECT_EQ(bitmap.cached_count, 1U);
  nalloc_slot_id next = nalloc_slot_id_invalid();
  ASSERT_TRUE(nalloc_local_bitmap_take_slot(&bitmap, &next));
  EXPECT_EQ(next.value, 0U);
  EXPECT_EQ(bitmap.cached_count, 0U);
}

TEST(Bitmap, EntirelyAvailableOneWordShapeCanResumeInAddressOrder) {
  nalloc_local_bitmap bitmap{};
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&bitmap, 4U, true));
  std::array<nalloc_slot_id, 4U> slots{};
  for (nalloc_slot_id &slot : slots) {
    ASSERT_TRUE(nalloc_local_bitmap_allocate(&bitmap, &slot));
  }
  for (const nalloc_slot_id slot : slots) {
    nalloc_local_bitmap_return(&bitmap, slot);
  }
  ASSERT_EQ(nalloc_local_bitmap_available(&bitmap), 4U);

  nalloc_local_bitmap_set_all_available_contiguous(&bitmap);
  ASSERT_TRUE(nalloc_local_bitmap_is_canonical(&bitmap));
  for (std::uint16_t expected = 0U; expected < 4U; ++expected) {
    nalloc_slot_id slot = nalloc_slot_id_invalid();
    ASSERT_TRUE(nalloc_local_bitmap_allocate(&bitmap, &slot));
    EXPECT_EQ(slot.value, expected);
  }
}

TEST(Bitmap, CacheOverflowUsesBackingBitmapWithoutFastPathRepair) {
  nalloc_local_bitmap bitmap{};
  constexpr std::uint16_t slot_count = NALLOC_BITMAP_SLOT_CACHE_CAPACITY + 1U;
  constexpr std::uint8_t overflow_word = static_cast<std::uint8_t>(
      NALLOC_BITMAP_SLOT_CACHE_CAPACITY / NALLOC_BITMAP_WORD_BITS);
  constexpr std::uint8_t overflow_bit = static_cast<std::uint8_t>(
      NALLOC_BITMAP_SLOT_CACHE_CAPACITY % NALLOC_BITMAP_WORD_BITS);
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&bitmap, slot_count, false));
  for (std::uint16_t slot = 0U; slot <= NALLOC_BITMAP_SLOT_CACHE_CAPACITY;
       ++slot) {
    ASSERT_TRUE(
        nalloc_local_bitmap_try_return(&bitmap, nalloc_slot_id_make(slot)));
  }
  EXPECT_EQ(bitmap.cached_count, NALLOC_BITMAP_SLOT_CACHE_CAPACITY);
  EXPECT_EQ(bitmap.nonempty_word_mask, UINT8_C(1) << overflow_word);
  EXPECT_EQ(bitmap.free_words[overflow_word], UINT64_C(1) << overflow_bit);
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(&bitmap),
            NALLOC_BITMAP_SLOT_CACHE_CAPACITY + 1U);

  for (std::uint16_t expected = NALLOC_BITMAP_SLOT_CACHE_CAPACITY;
       expected > 0U; --expected) {
    nalloc_slot_id allocated = nalloc_slot_id_invalid();
    ASSERT_TRUE(nalloc_local_bitmap_take_slot(&bitmap, &allocated));
    EXPECT_EQ(allocated.value, expected - 1U);
  }
  nalloc_slot_id overflow = nalloc_slot_id_invalid();
  ASSERT_TRUE(nalloc_local_bitmap_allocate(&bitmap, &overflow));
  EXPECT_EQ(overflow.value, NALLOC_BITMAP_SLOT_CACHE_CAPACITY);
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(&bitmap), 0U);
}

TEST(Bitmap, FragmentedFallbackBatchesSingletonSlots) {
  nalloc_local_bitmap bitmap{};
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&bitmap, 128U, false));
  for (std::uint16_t slot = 0U; slot < NALLOC_BITMAP_SLOT_CACHE_CAPACITY;
       ++slot) {
    ASSERT_TRUE(
        nalloc_local_bitmap_try_return(&bitmap, nalloc_slot_id_make(slot)));
  }
  for (std::uint16_t slot = 22U; slot < 64U; slot += 2U) {
    ASSERT_TRUE(
        nalloc_local_bitmap_try_return(&bitmap, nalloc_slot_id_make(slot)));
  }
  nalloc_slot_id allocated = nalloc_slot_id_invalid();
  for (std::uint16_t expected = NALLOC_BITMAP_SLOT_CACHE_CAPACITY;
       expected > 0U; --expected) {
    ASSERT_TRUE(nalloc_local_bitmap_take_slot(&bitmap, &allocated));
    EXPECT_EQ(allocated.value, expected - 1U);
  }

  ASSERT_TRUE(nalloc_local_bitmap_allocate(&bitmap, &allocated));
  EXPECT_EQ(allocated.value, 22U);
  EXPECT_EQ(bitmap.cached_count, NALLOC_BITMAP_SLOT_CACHE_CAPACITY - 1U);
  EXPECT_EQ(bitmap.contiguous_slot_count, 0U);
  for (std::uint16_t expected = 24U; expected < 64U; expected += 2U) {
    ASSERT_TRUE(nalloc_local_bitmap_take_slot(&bitmap, &allocated));
    EXPECT_EQ(allocated.value, expected);
  }
  EXPECT_FALSE(nalloc_local_bitmap_take_slot(&bitmap, &allocated));
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(&bitmap), 0U);
}

TEST(Bitmap, TryOperationsRejectInvalidStateAndSlots) {
  nalloc_local_bitmap local{};
  EXPECT_FALSE(nalloc_local_bitmap_initialize(nullptr, 64U, true));
  EXPECT_FALSE(nalloc_local_bitmap_initialize(&local, 0U, true));
  EXPECT_FALSE(nalloc_local_bitmap_initialize(
      &local, static_cast<std::uint16_t>(NALLOC_BITMAP_MAX_SLOTS + 1U), true));

  ASSERT_TRUE(nalloc_local_bitmap_initialize(&local, 65U, false));
  EXPECT_FALSE(
      nalloc_local_bitmap_try_return(&local, nalloc_slot_id_make(65U)));
  local.free_words[1] = UINT64_C(2);
  EXPECT_FALSE(nalloc_local_bitmap_is_canonical(&local));
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&local, 65U, false));
  local.cached_count = 1U;
  local.cached_slots[0] = 65U;
  EXPECT_FALSE(nalloc_local_bitmap_is_canonical(&local));
  local.cached_slots[0] = 1U;
  local.cached_slots[1] = 1U;
  local.cached_count = 2U;
  EXPECT_FALSE(nalloc_local_bitmap_is_canonical(&local));
  local.cached_count = NALLOC_BITMAP_SLOT_CACHE_CAPACITY + 1U;
  EXPECT_FALSE(nalloc_local_bitmap_is_canonical(&local));
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&local, 65U, false));
  local.first_contiguous_slot = 64U;
  local.contiguous_slot_count = 2U;
  EXPECT_FALSE(nalloc_local_bitmap_is_canonical(&local));
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&local, 65U, false));
  local.first_contiguous_slot = 63U;
  local.contiguous_slot_count = 2U;
  EXPECT_FALSE(nalloc_local_bitmap_is_canonical(&local));
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&local, 65U, false));
  local.cached_count = 1U;
  local.cached_slots[0] = 1U;
  local.first_contiguous_slot = 1U;
  local.contiguous_slot_count = 1U;
  EXPECT_FALSE(nalloc_local_bitmap_is_canonical(&local));

  ASSERT_TRUE(nalloc_test_bitmap_records_reset(7U, 65U, false));
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(7U);
  EXPECT_FALSE(
      nalloc_remote_bitmap_try_return(nullptr, 65U, nalloc_slot_id_make(1U)));
  EXPECT_FALSE(
      nalloc_remote_bitmap_try_return(remote, 0U, nalloc_slot_id_make(1U)));
  EXPECT_FALSE(
      nalloc_remote_bitmap_try_return(remote, 65U, nalloc_slot_id_make(65U)));
  EXPECT_EQ(nalloc_remote_bitmap_pending(remote, 1U), 0U);
  EXPECT_EQ(nalloc_remote_bitmap_pending(nullptr, 1U), 0U);
  EXPECT_EQ(nalloc_remote_bitmap_pending(remote, 0U), 0U);
  EXPECT_EQ(
      nalloc_remote_bitmap_pending(
          remote, static_cast<std::uint8_t>(NALLOC_BITMAP_MAX_WORDS + 1U)),
      0U);
  EXPECT_FALSE(nalloc_remote_bitmap_atomics_are_lock_free(nullptr));
}

TEST(Bitmap, RemoteDuplicateAndOwnerOverlapAreReported) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(1U, 128U, false));
  nalloc_local_bitmap *local = nalloc_test_local_bitmap(1U);
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(1U);

  EXPECT_TRUE(
      nalloc_remote_bitmap_try_return(remote, 128U, nalloc_slot_id_make(73U)));
  EXPECT_FALSE(
      nalloc_remote_bitmap_try_return(remote, 128U, nalloc_slot_id_make(73U)));
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(local), 0U);
  EXPECT_EQ(nalloc_remote_bitmap_pending(remote, local->word_count), 1U);

  nalloc_bitmap_drain_result first{};
  ASSERT_TRUE(nalloc_remote_bitmap_try_drain(local, remote, &first));
  EXPECT_EQ(first.returned_count, 1U);
  EXPECT_FALSE(first.overlap_with_local);
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(local), 1U);

  EXPECT_TRUE(
      nalloc_remote_bitmap_try_return(remote, 128U, nalloc_slot_id_make(73U)));
  nalloc_bitmap_drain_result second{};
  ASSERT_TRUE(nalloc_remote_bitmap_try_drain(local, remote, &second));
  EXPECT_TRUE(second.overlap_with_local);
}

TEST(Bitmap, RemoteOverlapWithContiguousSlotsIsReported) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(2U, 64U, true));
  nalloc_local_bitmap *local = nalloc_test_local_bitmap(2U);
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(2U);
  nalloc_slot_id first = nalloc_slot_id_invalid();
  ASSERT_TRUE(nalloc_local_bitmap_allocate(local, &first));
  ASSERT_EQ(first.value, 0U);
  ASSERT_EQ(local->first_contiguous_slot, 1U);
  ASSERT_EQ(local->contiguous_slot_count, 63U);

  ASSERT_TRUE(
      nalloc_remote_bitmap_try_return(remote, 64U, nalloc_slot_id_make(1U)));
  nalloc_bitmap_snapshot snapshot{};
  EXPECT_FALSE(nalloc_bitmap_try_snapshot(local, remote, &snapshot));

  nalloc_bitmap_drain_result drain{};
  ASSERT_TRUE(nalloc_remote_bitmap_try_drain(local, remote, &drain));
  EXPECT_EQ(drain.returned_count, 1U);
  EXPECT_TRUE(drain.overlap_with_local);
}

TEST(Bitmap, ColdSnapshotDerivesDisjointLiveAndReturnedState) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(7U, 65U, true));
  nalloc_local_bitmap *local = nalloc_test_local_bitmap(7U);
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(7U);
  nalloc_slot_id first = nalloc_slot_id_invalid();
  nalloc_slot_id second = nalloc_slot_id_invalid();
  ASSERT_TRUE(nalloc_local_bitmap_allocate(local, &first));
  ASSERT_TRUE(nalloc_local_bitmap_allocate(local, &second));
  ASSERT_TRUE(nalloc_remote_bitmap_try_return(remote, 65U, second));

  nalloc_bitmap_snapshot snapshot{};
  ASSERT_TRUE(nalloc_bitmap_try_snapshot(local, remote, &snapshot));
  EXPECT_EQ(snapshot.available, 63U);
  EXPECT_EQ(snapshot.remote_pending, 1U);
  EXPECT_EQ(snapshot.live, 1U);

  ASSERT_TRUE(nalloc_local_bitmap_try_return(local, second));
  const nalloc_bitmap_snapshot unchanged{7U, 8U, 9U};
  snapshot = unchanged;
  EXPECT_FALSE(nalloc_bitmap_try_snapshot(local, remote, &snapshot));
  EXPECT_EQ(snapshot.available, unchanged.available);
  EXPECT_EQ(snapshot.remote_pending, unchanged.remote_pending);
  EXPECT_EQ(snapshot.live, unchanged.live);
}

TEST(Bitmap, RemoteFastPathDrainsAcrossAllWords) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(2U, 256U, false));
  nalloc_local_bitmap *local = nalloc_test_local_bitmap(2U);
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(2U);

  constexpr std::array<std::uint16_t, 4> slots{1U, 65U, 129U, 255U};
  for (const std::uint16_t slot : slots) {
    nalloc_remote_bitmap_return(remote, nalloc_slot_id_make(slot));
  }
  EXPECT_EQ(nalloc_remote_bitmap_pending(remote, local->word_count),
            slots.size());
  nalloc_remote_bitmap_drain(local, remote);
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(local), slots.size());
  EXPECT_EQ(nalloc_remote_bitmap_pending(remote, local->word_count), 0U);
}

TEST(Bitmap, RemoteReturnsAreNotLostDuringDrain) {
  constexpr std::size_t producer_count = 4U;
  ASSERT_TRUE(
      nalloc_test_bitmap_records_reset(3U, NALLOC_BITMAP_MAX_SLOTS, false));
  nalloc_local_bitmap *local = nalloc_test_local_bitmap(3U);
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(3U);

  std::array<std::uint32_t, NALLOC_BITMAP_MAX_SLOTS> publication{};
  std::array<std::thread, producer_count> producers;
  std::atomic<bool> start{false};
  std::atomic<std::size_t> finished{0U};

  for (std::size_t producer = 0U; producer < producer_count; ++producer) {
    producers[producer] = std::thread([&, producer] {
      while (!start.load(std::memory_order_acquire)) {
      }
      for (std::size_t slot = producer; slot < publication.size();
           slot += producer_count) {
        publication[slot] = static_cast<std::uint32_t>(slot + 1U);
        nalloc_remote_bitmap_return(
            remote, nalloc_slot_id_make(static_cast<std::uint16_t>(slot)));
      }
      finished.fetch_add(1U, std::memory_order_release);
    });
  }

  start.store(true, std::memory_order_release);
  std::uint32_t returned_count = 0U;
  bool drain_succeeded = true;
  while (finished.load(std::memory_order_acquire) != producer_count) {
    nalloc_bitmap_drain_result result{};
    if (!nalloc_remote_bitmap_try_drain(local, remote, &result)) {
      drain_succeeded = false;
      break;
    }
    returned_count += result.returned_count;
    for (std::size_t word = 0U; word < NALLOC_BITMAP_MAX_WORDS; ++word) {
      std::uint64_t bits = result.returned_words[word];
      while (bits != 0U) {
        const unsigned int bit = nalloc_u64_trailing_zeroes(bits);
        const std::size_t slot = word * NALLOC_BITMAP_WORD_BITS + bit;
        EXPECT_EQ(publication[slot], slot + 1U);
        bits &= bits - 1U;
      }
    }
  }
  for (auto &producer : producers) {
    producer.join();
  }
  ASSERT_TRUE(drain_succeeded);
  nalloc_bitmap_drain_result final_result{};
  ASSERT_TRUE(nalloc_remote_bitmap_try_drain(local, remote, &final_result));
  returned_count += final_result.returned_count;

  EXPECT_EQ(returned_count, NALLOC_BITMAP_MAX_SLOTS);
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(local),
            NALLOC_BITMAP_MAX_SLOTS);
  EXPECT_EQ(nalloc_remote_bitmap_pending(remote, local->word_count), 0U);
}

} // namespace
