#include <array>
#include <atomic>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/unit_slab.h"
#include "test-support/bitmap_records.h"

namespace {

TEST(UnitSlab, FreezesBoundedExternalMetadataShapes) {
  EXPECT_EQ(NALLOC_UNIT_SLAB_MAX_CELLS, 512U);
  EXPECT_EQ(NALLOC_UNIT_SLAB_WORDS, 8U);
  EXPECT_EQ(sizeof(nalloc_unit_slab_head), 32U);
  EXPECT_EQ(sizeof(nalloc_unit_slab_active), 8U);
  EXPECT_EQ(sizeof(nalloc_unit_slab_local_returns), 64U);
  EXPECT_EQ(alignof(nalloc_unit_slab_local_returns), 64U);
  EXPECT_EQ(sizeof(nalloc_unit_slab_drain_result), 72U);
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

  nalloc_unit_slab_drain_result drained{};
  ASSERT_TRUE(nalloc_unit_slab_drain_checked(&local, remote, 512U, &drained));
  EXPECT_EQ(drained.returned_count, 4U);
  EXPECT_FALSE(drained.overlap);
  EXPECT_FALSE(drained.out_of_shape);
  EXPECT_EQ(drained.returned_words[0] & UINT64_C(1), UINT64_C(1));
  EXPECT_EQ(drained.returned_words[1] & UINT64_C(1), UINT64_C(1));
  EXPECT_EQ(drained.returned_words[3] & (UINT64_C(1) << 63U), UINT64_C(1)
                                                                  << 63U);
  EXPECT_EQ(drained.returned_words[7] & (UINT64_C(1) << 63U), UINT64_C(1)
                                                                  << 63U);

  nalloc_unit_slab_drain_result empty{};
  ASSERT_TRUE(
      nalloc_unit_slab_returns_snapshot_checked(&local, remote, 512U, &empty));
  EXPECT_EQ(empty.returned_count, 0U);
}

TEST(UnitSlab, DrainReportsOwnerRemoteOverlapAndOutOfShapeBits) {
  ASSERT_TRUE(nalloc_test_bitmap_records_reset(1U, 1U, false));
  nalloc_unit_slab_remote_returns *const remote = nalloc_test_remote_bitmap(1U);
  ASSERT_NE(remote, nullptr);
  nalloc_unit_slab_local_returns local{};
  ASSERT_TRUE(nalloc_unit_slab_return_local_checked(&local, 130U, 65U));
  ASSERT_TRUE(nalloc_unit_slab_return_remote_checked(remote, 130U, 65U));
  nalloc_unit_slab_return_remote_unchecked(remote, 511U);

  nalloc_unit_slab_drain_result drained{};
  ASSERT_TRUE(nalloc_unit_slab_drain_checked(&local, remote, 130U, &drained));
  EXPECT_TRUE(drained.overlap);
  EXPECT_TRUE(drained.out_of_shape);
  EXPECT_EQ(drained.returned_count, 2U);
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
    nalloc_unit_slab_drain_result drained{};
    ASSERT_TRUE(nalloc_unit_slab_drain_checked(&local, remote, 512U, &drained));
    for (std::size_t word = 0U; word < observed.size(); ++word) {
      EXPECT_EQ(observed[word] & drained.returned_words[word], 0U);
      observed[word] |= drained.returned_words[word];
    }
  } while (finished.load(std::memory_order_acquire) != publishers.size());
  for (std::thread &publisher : publishers) {
    publisher.join();
  }
  nalloc_unit_slab_drain_result final{};
  ASSERT_TRUE(nalloc_unit_slab_drain_checked(&local, remote, 512U, &final));
  for (std::size_t word = 0U; word < observed.size(); ++word) {
    EXPECT_EQ(observed[word] & final.returned_words[word], 0U);
    observed[word] |= final.returned_words[word];
    EXPECT_EQ(observed[word], UINT64_MAX);
  }
}

} // namespace
