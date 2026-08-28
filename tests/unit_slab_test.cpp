#include <array>
#include <atomic>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/unit_slab.h"
#include "test-support/bitmap_records.h"

namespace {

std::uint16_t
returned_count(const std::uint64_t words[NALLOC_UNIT_SLAB_WORDS]) {
  std::uint16_t count = 0U;
  for (std::size_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    std::uint64_t starts = words[word];
    while (starts != 0U) {
      ++count;
      starts &= starts - UINT64_C(1);
    }
  }
  return count;
}

TEST(UnitSlab, FreezesBoundedExternalMetadataShapes) {
  EXPECT_EQ(NALLOC_UNIT_SLAB_MAX_CELLS, 512U);
  EXPECT_EQ(NALLOC_UNIT_SLAB_WORDS, 8U);
  EXPECT_EQ(sizeof(nalloc_unit_slab_head), 32U);
  EXPECT_EQ(sizeof(nalloc_unit_slab_active), 8U);
  EXPECT_EQ(sizeof(nalloc_unit_slab_local_returns), 64U);
  EXPECT_EQ(alignof(nalloc_unit_slab_local_returns), 64U);
  EXPECT_EQ(sizeof(nalloc_unit_slab_drain_summary), 2U);
}

TEST(UnitSlab, ZeroActiveTransitionsThenConsumesVariableRuns) {
  nalloc_unit_slab_active active{};
  nalloc_page_id unchanged = nalloc_page_id_make(UINT32_C(717));
  EXPECT_FALSE(nalloc_unit_slab_consume_unchecked(&active, 1U, &unchanged));
  EXPECT_EQ(unchanged.value, 717U);

  active = {nalloc_page_id_make(UINT32_C(1000)), 10U};
  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_unit_slab_consume_unchecked(&active, 3U, &first));
  EXPECT_EQ(first.value, 1000U);
  EXPECT_EQ(active.next_page.value, 1003U);
  EXPECT_EQ(active.remaining_pages, 7U);
  ASSERT_TRUE(nalloc_unit_slab_consume_unchecked(&active, 7U, &first));
  EXPECT_EQ(first.value, 1003U);
  EXPECT_EQ(active.remaining_pages, 0U);
  EXPECT_FALSE(nalloc_unit_slab_consume_unchecked(&active, 1U, &first));
}

TEST(UnitSlab, VariableOwnerRewindsOnlyTheMostRecentRunInTheSameSlab) {
  nalloc_unit_slab_active active{nalloc_page_id_make(UINT32_C(120)), 40U};
  EXPECT_FALSE(nalloc_unit_slab_try_rewind_unchecked(
      &active, nalloc_page_id_make(UINT32_C(100)), 80U,
      nalloc_page_id_make(UINT32_C(110)), 9U));
  EXPECT_EQ(active.next_page.value, 120U);
  EXPECT_EQ(active.remaining_pages, 40U);
  EXPECT_FALSE(nalloc_unit_slab_try_rewind_unchecked(
      &active, nalloc_page_id_make(UINT32_C(121)), 80U,
      nalloc_page_id_make(UINT32_C(111)), 9U));
  ASSERT_TRUE(nalloc_unit_slab_try_rewind_unchecked(
      &active, nalloc_page_id_make(UINT32_C(100)), 80U,
      nalloc_page_id_make(UINT32_C(111)), 9U));
  EXPECT_EQ(active.next_page.value, 111U);
  EXPECT_EQ(active.remaining_pages, 49U);
}

TEST(UnitSlab, FixedOwnerSpecializationConsumesPreparedSlots) {
  nalloc_local_bitmap bitmap{};
  ASSERT_TRUE(nalloc_local_bitmap_initialize(&bitmap, 65U, true));
  nalloc_slot_id first = nalloc_slot_id_invalid();
  ASSERT_TRUE(nalloc_local_bitmap_allocate_transition(&bitmap, &first));
  EXPECT_EQ(first.value, 0U);
  nalloc_slot_id second = nalloc_slot_id_invalid();
  ASSERT_TRUE(nalloc_unit_slab_consume_fixed_unchecked(&bitmap, &second));
  EXPECT_EQ(second.value, 1U);
  nalloc_unit_slab_return_fixed_local_unchecked(&bitmap, second);
  nalloc_slot_id returned = nalloc_slot_id_invalid();
  ASSERT_TRUE(nalloc_unit_slab_consume_fixed_unchecked(&bitmap, &returned));
  EXPECT_EQ(returned.value, second.value);
}

TEST(UnitSlab, PrivateVariableReturnsDrainAcrossAllWords) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(0U, 1U, false));
  nalloc_unit_slab_head head{};
  nalloc_unit_slab_local_returns local{};
  nalloc_unit_slab_remote_returns *const remote = nalloc_test_remote_bitmap(0U);
  ASSERT_NE(remote, nullptr);
  ASSERT_TRUE(nalloc_unit_slab_initialize_private(
      nalloc_page_id_make(UINT32_C(100)), nalloc_owner_token_make(UINT32_C(9)),
      UINT32_C(11), 512U, 1U, &head, &local, remote));
  nalloc_geometry geometry{};
  geometry.page_count = UINT32_C(1000);
  EXPECT_TRUE(nalloc_unit_slab_head_is_canonical(&geometry, &head));

  ASSERT_TRUE(nalloc_unit_slab_return_local_checked(&local, 512U, 0U));
  ASSERT_TRUE(nalloc_unit_slab_return_local_checked(&local, 512U, 255U));
  ASSERT_TRUE(nalloc_unit_slab_return_remote_checked(remote, 512U, 64U));
  ASSERT_TRUE(nalloc_unit_slab_return_remote_checked(remote, 512U, 511U));
  EXPECT_FALSE(nalloc_unit_slab_return_remote_checked(remote, 512U, 511U));

  std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> returned{};
  nalloc_unit_slab_drain_summary drained{};
  ASSERT_TRUE(nalloc_unit_slab_drain_checked(&local, remote, 512U,
                                             returned.data(), &drained));
  EXPECT_EQ(returned_count(returned.data()), 4U);
  EXPECT_FALSE(drained.overlap);
  EXPECT_FALSE(drained.out_of_shape);
  EXPECT_EQ(returned[0] & UINT64_C(1), UINT64_C(1));
  EXPECT_EQ(returned[1] & UINT64_C(1), UINT64_C(1));
  EXPECT_EQ(returned[3] & (UINT64_C(1) << 63U), UINT64_C(1) << 63U);
  EXPECT_EQ(returned[7] & (UINT64_C(1) << 63U), UINT64_C(1) << 63U);

  std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> empty_words{};
  nalloc_unit_slab_drain_summary empty{};
  ASSERT_TRUE(nalloc_unit_slab_returns_snapshot_checked(
      &local, remote, 512U, empty_words.data(), &empty));
  EXPECT_TRUE(nalloc_unit_slab_returned_words_are_empty(empty_words.data()));
}

TEST(UnitSlab, DrainReportsOwnerRemoteOverlapAndOutOfShapeBits) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(1U, 1U, false));
  nalloc_unit_slab_remote_returns *const remote = nalloc_test_remote_bitmap(1U);
  ASSERT_NE(remote, nullptr);
  nalloc_unit_slab_local_returns local{};
  ASSERT_TRUE(nalloc_unit_slab_return_local_checked(&local, 130U, 65U));
  ASSERT_TRUE(nalloc_unit_slab_return_remote_checked(remote, 130U, 65U));
  nalloc_unit_slab_return_remote_unchecked(remote, 511U);

  std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> returned{};
  nalloc_unit_slab_drain_summary drained{};
  ASSERT_TRUE(nalloc_unit_slab_drain_checked(&local, remote, 130U,
                                             returned.data(), &drained));
  EXPECT_TRUE(drained.overlap);
  EXPECT_TRUE(drained.out_of_shape);
  EXPECT_EQ(returned_count(returned.data()), 2U);
}

TEST(UnitSlab, RejectsInvalidDrainInputsWithoutChangingOutput) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(3U, 1U, false));
  nalloc_unit_slab_remote_returns *const remote = nalloc_test_remote_bitmap(3U);
  ASSERT_NE(remote, nullptr);
  nalloc_unit_slab_local_returns local{};
  std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> returned;
  returned.fill(UINT64_C(0xaaaaaaaaaaaaaaaa));
  nalloc_unit_slab_drain_summary summary{true, true};

  EXPECT_FALSE(nalloc_unit_slab_drain_checked(nullptr, remote, 512U,
                                              returned.data(), &summary));
  EXPECT_FALSE(nalloc_unit_slab_drain_checked(&local, remote, 0U,
                                              returned.data(), &summary));
  EXPECT_FALSE(nalloc_unit_slab_drain_checked(&local, remote, 513U,
                                              returned.data(), &summary));
  EXPECT_FALSE(
      nalloc_unit_slab_drain_checked(&local, remote, 512U, nullptr, &summary));
  EXPECT_FALSE(nalloc_unit_slab_drain_checked(&local, remote, 512U,
                                              returned.data(), nullptr));
  EXPECT_EQ(returned[0], UINT64_C(0xaaaaaaaaaaaaaaaa));
  EXPECT_TRUE(summary.overlap);
  EXPECT_TRUE(summary.out_of_shape);

  std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> empty{};
  EXPECT_TRUE(nalloc_unit_slab_returned_words_are_empty(empty.data()));
  empty[7] = UINT64_C(1);
  EXPECT_FALSE(nalloc_unit_slab_returned_words_are_empty(empty.data()));
  EXPECT_FALSE(nalloc_unit_slab_returned_words_are_empty(nullptr));
}

TEST(UnitSlab, ConcurrentRemoteReturnsAreNotLostDuringOwnerDrain) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(2U, 1U, false));
  nalloc_unit_slab_remote_returns *const remote = nalloc_test_remote_bitmap(2U);
  ASSERT_NE(remote, nullptr);
  nalloc_unit_slab_local_returns local{};
  std::atomic_bool start{false};
  std::atomic_uint finished{0U};
  std::array<std::thread, 4U> publishers;
  for (std::size_t publisher = 0U; publisher < publishers.size(); ++publisher) {
    publishers[publisher] = std::thread([&, publisher] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (std::uint16_t cell = static_cast<std::uint16_t>(publisher);
           cell < 512U; cell += 4U) {
        nalloc_unit_slab_return_remote_unchecked(remote, cell);
      }
      finished.fetch_add(1U, std::memory_order_release);
    });
  }

  std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> observed{};
  start.store(true, std::memory_order_release);
  do {
    std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> returned{};
    nalloc_unit_slab_drain_summary drained{};
    ASSERT_TRUE(nalloc_unit_slab_drain_checked(&local, remote, 512U,
                                               returned.data(), &drained));
    for (std::size_t word = 0U; word < observed.size(); ++word) {
      EXPECT_EQ(observed[word] & returned[word], 0U);
      observed[word] |= returned[word];
    }
  } while (finished.load(std::memory_order_acquire) != publishers.size());
  for (std::thread &publisher : publishers) {
    publisher.join();
  }
  std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> returned{};
  nalloc_unit_slab_drain_summary final{};
  ASSERT_TRUE(nalloc_unit_slab_drain_checked(&local, remote, 512U,
                                             returned.data(), &final));
  for (std::size_t word = 0U; word < observed.size(); ++word) {
    EXPECT_EQ(observed[word] & returned[word], 0U);
    observed[word] |= returned[word];
    EXPECT_EQ(observed[word], UINT64_MAX);
  }
}

} // namespace
