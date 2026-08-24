#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/abandoned_set.h"
#include "test-support/abandoned_sets.h"
#include "test-support/owner_registry_records.h"

namespace {

constexpr std::uint16_t record_count = NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT;

nalloc_abandoned_set *reset_set(std::uint8_t index) {
  EXPECT_TRUE(nalloc_test_abandoned_set_reset(index));
  return nalloc_test_abandoned_set(index);
}

void reset_records() {
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, record_count));
}

nalloc_owner_token activate_and_abandon(std::uint16_t slot) {
  nalloc_owner_token token{};
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(slot);
  EXPECT_EQ(nalloc_owner_registry_activate(record, slot, &token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_owner_registry_abandon(record, token),
            NALLOC_OWNER_REGISTRY_OK);
  return token;
}

nalloc_owner_registry_state state_of(std::uint16_t slot) {
  nalloc_owner_registry_snapshot snapshot{};
  EXPECT_TRUE(nalloc_owner_registry_snapshot_read(
      nalloc_test_owner_registry_record(slot), &snapshot));
  return snapshot.state;
}

std::uint16_t pending(const nalloc_abandoned_set *set,
                      std::uint16_t count = record_count) {
  std::uint16_t result = UINT16_MAX;
  EXPECT_TRUE(nalloc_abandoned_set_pending_count(set, count, &result));
  return result;
}

TEST(AbandonedSet, UsesCompactPointerFreeLockFreeMaximumPlane) {
  nalloc_abandoned_set *const set = reset_set(0U);
  EXPECT_EQ(nalloc_test_abandoned_set_size(),
            NALLOC_ABANDONED_SET_RECORD_BYTES);
  EXPECT_EQ(nalloc_test_abandoned_set_alignment(), 64U);
  EXPECT_TRUE(nalloc_abandoned_set_atomics_are_lock_free(set));
  EXPECT_TRUE(nalloc_abandoned_set_is_canonical(
      set, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX));
  EXPECT_EQ(pending(set, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX), 0U);
}

TEST(AbandonedSet, PublishesIdempotentlyAndBeginsExactAdoption) {
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  const nalloc_owner_token token = activate_and_abandon(65U);
  ASSERT_EQ(nalloc_abandoned_set_publish(set,
                                         nalloc_test_owner_registry_record(0U),
                                         record_count, token),
            NALLOC_ABANDONED_SET_OK);
  ASSERT_EQ(nalloc_abandoned_set_publish(set,
                                         nalloc_test_owner_registry_record(0U),
                                         record_count, token),
            NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(pending(set), 1U);

  nalloc_owner_token adopting = nalloc_owner_token_invalid();
  ASSERT_EQ(
      nalloc_abandoned_set_try_adopt(set, nalloc_test_owner_registry_record(0U),
                                     record_count, 1U, 1U, &adopting),
      NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(adopting.value, token.value);
  EXPECT_EQ(state_of(65U), NALLOC_OWNER_REGISTRY_ADOPTING);
  EXPECT_EQ(pending(set), 0U);
  EXPECT_EQ(nalloc_owner_registry_publish_adopted(
                nalloc_test_owner_registry_record(65U), token),
            NALLOC_OWNER_REGISTRY_OK);
}

TEST(AbandonedSet, RegistryScanFindsPublisherPausedBeforeSignal) {
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  const nalloc_owner_token token = activate_and_abandon(7U);
  EXPECT_EQ(pending(set), 0U);
  nalloc_owner_token adopting = nalloc_owner_token_make(999U);
  ASSERT_EQ(
      nalloc_abandoned_set_try_adopt(set, nalloc_test_owner_registry_record(0U),
                                     record_count, 0U, 1U, &adopting),
      NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(adopting.value, token.value);
  EXPECT_EQ(state_of(7U), NALLOC_OWNER_REGISTRY_ADOPTING);
}

TEST(AbandonedSet, RegistryScanRecoversAfterCandidateWasCleared) {
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  const nalloc_owner_token token = activate_and_abandon(11U);
  ASSERT_EQ(nalloc_abandoned_set_publish(set,
                                         nalloc_test_owner_registry_record(0U),
                                         record_count, token),
            NALLOC_ABANDONED_SET_OK);
  ASSERT_TRUE(nalloc_test_abandoned_set_force_group(0U, 0U, UINT64_C(0)));
  nalloc_owner_token adopting{};
  ASSERT_EQ(
      nalloc_abandoned_set_try_adopt(set, nalloc_test_owner_registry_record(0U),
                                     record_count, 0U, 1U, &adopting),
      NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(adopting.value, token.value);
}

TEST(AbandonedSet, SearchBudgetDoesNotInspectAnotherGroup) {
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  const nalloc_owner_token token = activate_and_abandon(130U);
  nalloc_owner_token output = nalloc_owner_token_make(777U);
  EXPECT_EQ(
      nalloc_abandoned_set_try_adopt(set, nalloc_test_owner_registry_record(0U),
                                     record_count, 0U, 2U, &output),
      NALLOC_ABANDONED_SET_NONE);
  EXPECT_EQ(output.value, 777U);
  ASSERT_EQ(
      nalloc_abandoned_set_try_adopt(set, nalloc_test_owner_registry_record(0U),
                                     record_count, 2U, 1U, &output),
      NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(output.value, token.value);
}

TEST(AbandonedSet, StaleSignalIsSafeAcrossSlotGenerationReuse) {
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  constexpr std::uint16_t slot = 17U;
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(slot);
  const nalloc_owner_token first = activate_and_abandon(slot);
  ASSERT_EQ(nalloc_abandoned_set_publish(set,
                                         nalloc_test_owner_registry_record(0U),
                                         record_count, first),
            NALLOC_ABANDONED_SET_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_adoption(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_publish_adopted(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_close(record, first,
                                              NALLOC_OWNER_REGISTRY_ACTIVE),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_finish_close(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_owner_token second{};
  ASSERT_EQ(nalloc_owner_registry_activate(record, slot, &second),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_NE(second.value, first.value);

  nalloc_owner_token output = nalloc_owner_token_make(888U);
  EXPECT_EQ(
      nalloc_abandoned_set_try_adopt(set, nalloc_test_owner_registry_record(0U),
                                     record_count, 0U, 1U, &output),
      NALLOC_ABANDONED_SET_NONE);
  EXPECT_EQ(output.value, 888U);
  EXPECT_EQ(pending(set), 0U);

  ASSERT_EQ(nalloc_owner_registry_abandon(record, second),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(
      nalloc_abandoned_set_try_adopt(set, nalloc_test_owner_registry_record(0U),
                                     record_count, 0U, 1U, &output),
      NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(output.value, second.value);
}

TEST(AbandonedSet, ExactlyOneConcurrentAdopterWins) {
  constexpr std::size_t thread_count = 16U;
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  const nalloc_owner_token token = activate_and_abandon(23U);
  ASSERT_EQ(nalloc_abandoned_set_publish(set,
                                         nalloc_test_owner_registry_record(0U),
                                         record_count, token),
            NALLOC_ABANDONED_SET_OK);
  std::array<nalloc_abandoned_set_result, thread_count> results{};
  std::array<nalloc_owner_token, thread_count> outputs{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      results[thread] = nalloc_abandoned_set_try_adopt(
          set, nalloc_test_owner_registry_record(0U), record_count, 0U, 1U,
          &outputs[thread]);
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  std::size_t winners = 0U;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    if (results[thread] == NALLOC_ABANDONED_SET_OK) {
      ++winners;
      EXPECT_EQ(outputs[thread].value, token.value);
    } else {
      EXPECT_EQ(results[thread], NALLOC_ABANDONED_SET_NONE);
    }
  }
  EXPECT_EQ(winners, 1U);
}

TEST(AbandonedSet, ConcurrentDuplicatePublishersLeaveOneLevelSignal) {
  constexpr std::size_t thread_count = 16U;
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  const nalloc_owner_token token = activate_and_abandon(31U);
  std::array<std::thread, thread_count> threads;
  std::atomic_bool failed{false};
  for (std::thread &thread : threads) {
    thread = std::thread([&] {
      if (nalloc_abandoned_set_publish(
              set, nalloc_test_owner_registry_record(0U), record_count,
              token) != NALLOC_ABANDONED_SET_OK) {
        failed.store(true, std::memory_order_relaxed);
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  EXPECT_EQ(pending(set), 1U);
}

TEST(AbandonedSet, FindsFinalPartialGroupAtProductionCeiling) {
  constexpr std::uint16_t count = NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX;
  nalloc_abandoned_set *const set = reset_set(0U);
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, record_count));
  constexpr std::uint16_t slot = record_count - 1U;
  const nalloc_owner_token token = activate_and_abandon(slot);
  ASSERT_EQ(nalloc_abandoned_set_publish(set,
                                         nalloc_test_owner_registry_record(0U),
                                         record_count, token),
            NALLOC_ABANDONED_SET_OK);
  nalloc_owner_token output{};
  ASSERT_EQ(nalloc_abandoned_set_try_adopt(
                set, nalloc_test_owner_registry_record(0U), record_count,
                NALLOC_ABANDONED_SET_GROUP_COUNT - 1U, 1U, &output),
            NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(output.value, token.value);
  EXPECT_TRUE(nalloc_abandoned_set_is_canonical(set, count));
}

TEST(AbandonedSet, MapsNodeLocalBitsOverANonzeroGlobalSlotRange) {
  constexpr std::uint16_t first_slot = 128U;
  constexpr std::uint16_t count = 64U;
  constexpr std::uint16_t local_slot = 2U;
  constexpr std::uint16_t global_slot = first_slot + local_slot;
  nalloc_abandoned_set *const set = reset_set(0U);
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, count));
  nalloc_owner_registry_record *const records =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_registry_record *const local_record =
      nalloc_test_owner_registry_record(local_slot);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(local_record, global_slot, &token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_abandon(local_record, token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_abandoned_set_publish_range(set, records, first_slot, count,
                                               token),
            NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(pending(set, count), 1U);

  nalloc_owner_token adopting = nalloc_owner_token_invalid();
  ASSERT_EQ(nalloc_abandoned_set_try_adopt_range(set, records, first_slot,
                                                 count, 0U, 1U, &adopting),
            NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(adopting.value, token.value);
  EXPECT_EQ(state_of(local_slot), NALLOC_OWNER_REGISTRY_ADOPTING);

  nalloc_owner_registry_record *const outside_record =
      nalloc_test_owner_registry_record(3U);
  nalloc_owner_token outside{};
  ASSERT_EQ(
      nalloc_owner_registry_activate(outside_record, first_slot - 1U, &outside),
      NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_abandon(outside_record, outside),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_abandoned_set_publish_range(set, records, first_slot, count,
                                               outside),
            NALLOC_ABANDONED_SET_INVALID);
}

TEST(AbandonedSet, CircularSearchWrapsToTheFirstGroup) {
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  const nalloc_owner_token token = activate_and_abandon(5U);
  ASSERT_EQ(nalloc_abandoned_set_publish(set,
                                         nalloc_test_owner_registry_record(0U),
                                         record_count, token),
            NALLOC_ABANDONED_SET_OK);
  nalloc_owner_token output{};
  ASSERT_EQ(nalloc_abandoned_set_try_adopt(
                set, nalloc_test_owner_registry_record(0U), record_count,
                NALLOC_ABANDONED_SET_GROUP_COUNT - 1U, 2U, &output),
            NALLOC_ABANDONED_SET_OK);
  EXPECT_EQ(output.value, token.value);
}

TEST(AbandonedSet, RejectsInvalidDimensionsStateAndNoncanonicalBits) {
  nalloc_abandoned_set *const set = reset_set(0U);
  reset_records();
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(
                nalloc_test_owner_registry_record(4U), 4U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_abandoned_set_publish(set,
                                         nalloc_test_owner_registry_record(0U),
                                         record_count, token),
            NALLOC_ABANDONED_SET_STATE_MISMATCH);
  EXPECT_EQ(nalloc_abandoned_set_publish(nullptr, nullptr, 0U, token),
            NALLOC_ABANDONED_SET_INVALID);
  nalloc_owner_token output = nalloc_owner_token_make(456U);
  EXPECT_EQ(
      nalloc_abandoned_set_try_adopt(set, nalloc_test_owner_registry_record(0U),
                                     record_count, 4U, 0U, &output),
      NALLOC_ABANDONED_SET_INVALID);
  EXPECT_EQ(output.value, 456U);
  EXPECT_FALSE(nalloc_abandoned_set_initialize(nullptr));
  EXPECT_FALSE(nalloc_abandoned_set_atomics_are_lock_free(nullptr));
  EXPECT_FALSE(nalloc_abandoned_set_pending_count(nullptr, 1U, nullptr));

  ASSERT_TRUE(
      nalloc_test_abandoned_set_force_group(0U, 1U, UINT64_C(1) << 63U));
  EXPECT_FALSE(nalloc_abandoned_set_is_canonical(set, 65U));
}

} // namespace
