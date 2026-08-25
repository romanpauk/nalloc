#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/owner_registry.h"
#include "test-support/owner_registry_records.h"
#include "test-support/run_head_records.h"

namespace {

constexpr std::uint64_t owner_raw(nalloc_owner_registry_state state,
                                  std::uint32_t publishers, std::uint16_t slot,
                                  std::uint32_t generation) {
  return static_cast<std::uint64_t>(state) |
         (static_cast<std::uint64_t>(publishers) << 3U) |
         (static_cast<std::uint64_t>(generation) << 23U) |
         (static_cast<std::uint64_t>(slot) << 43U);
}

constexpr std::uint64_t queue_raw(std::uint32_t version, std::uint32_t page) {
  return (static_cast<std::uint64_t>(version) << 32U) | page;
}

nalloc_owner_registry_record *reset_owner(std::uint16_t index) {
  EXPECT_TRUE(nalloc_test_owner_registry_record_reset(index));
  return nalloc_test_owner_registry_record(index);
}

nalloc_owner_registry_snapshot
owner_snapshot(const nalloc_owner_registry_record *record) {
  nalloc_owner_registry_snapshot snapshot{};
  EXPECT_TRUE(nalloc_owner_registry_snapshot_read(record, &snapshot));
  return snapshot;
}

nalloc_run_head_fields run_fields() {
  return {8192U, 2U, 0U, 0U, 12U, NALLOC_RUN_HEAD_FLAG_COMMITTED};
}

TEST(OwnerRegistry, EncodesStableCompactTokensAndCacheLineRecords) {
  nalloc_owner_registry_record *const record = reset_owner(0U);
  EXPECT_EQ(nalloc_test_owner_registry_record_size(),
            NALLOC_OWNER_REGISTRY_RECORD_BYTES);
  EXPECT_EQ(nalloc_test_owner_registry_record_alignment(), 64U);
  EXPECT_TRUE(nalloc_owner_registry_atomics_are_lock_free(record));
  EXPECT_TRUE(nalloc_owner_registry_is_canonical(record));

  nalloc_owner_token token{};
  ASSERT_TRUE(nalloc_owner_registry_token_make(
      NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - 1U,
      NALLOC_OWNER_REGISTRY_GENERATION_MAX, &token));
  std::uint16_t slot = 0U;
  std::uint32_t generation = 0U;
  ASSERT_TRUE(nalloc_owner_registry_token_decode(token, &slot, &generation));
  EXPECT_EQ(slot, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - 1U);
  EXPECT_EQ(generation, NALLOC_OWNER_REGISTRY_GENERATION_MAX);
  EXPECT_FALSE(nalloc_owner_registry_token_make(
      NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX, 1U, &token));
  EXPECT_FALSE(nalloc_owner_registry_token_make(0U, 0U, &token));
  EXPECT_FALSE(nalloc_owner_registry_token_decode(nalloc_owner_token_invalid(),
                                                  &slot, &generation));
}

TEST(OwnerRegistry, CompletesAbandonAdoptCloseAndGenerationReuse) {
  constexpr std::uint16_t slot = 7U;
  nalloc_owner_registry_record *const record = reset_owner(slot);
  nalloc_owner_token first{};
  ASSERT_EQ(nalloc_owner_registry_activate(record, slot, &first),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(owner_snapshot(record).state, NALLOC_OWNER_REGISTRY_ACTIVE);
  EXPECT_EQ(nalloc_owner_registry_record_for_token(
                nalloc_test_owner_registry_record(0U),
                NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT, first),
            record);

  ASSERT_EQ(nalloc_owner_registry_abandon(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_adoption(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_restore_abandoned(record, first),
            NALLOC_OWNER_REGISTRY_OK);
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
  EXPECT_NE(second.value, first.value);
  EXPECT_EQ(nalloc_owner_registry_abandon(record, first),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
  EXPECT_EQ(owner_snapshot(record).token.value, second.value);
}

TEST(OwnerRegistry, CloseNeverWaitsForPausedPublisher) {
  nalloc_owner_registry_record *const record = reset_owner(1U);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(record, 1U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_publisher_acquire(record, token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_close(record, token,
                                              NALLOC_OWNER_REGISTRY_ACTIVE),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_owner_registry_publisher_acquire(record, token),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
  EXPECT_EQ(nalloc_owner_registry_finish_close(record, token),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
  ASSERT_EQ(nalloc_owner_registry_publisher_release(record, token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_finish_close(record, token),
            NALLOC_OWNER_REGISTRY_OK);
}

TEST(OwnerRegistry, PublishesAndDrainsMetadataOnlyReturnedRun) {
  nalloc_owner_registry_record *const owner = reset_owner(2U);
  nalloc_run_head_record *const run = nalloc_test_run_head_record(0U);
  ASSERT_TRUE(nalloc_test_run_head_record_reset(0U));
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 2U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(run, token, run_fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_owner_registry_return_run(
                owner, token, nalloc_page_id_make(1000U), run, stamp),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_close(owner, token,
                                              NALLOC_OWNER_REGISTRY_ACTIVE),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_owner_registry_finish_close(owner, token),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);

  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_owner_registry_take_returned_runs(owner, token, &first),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(first.value, 1000U);
  nalloc_page_id next{};
  ASSERT_TRUE(nalloc_run_head_returned_next_read(run, stamp, &next));
  EXPECT_FALSE(nalloc_page_id_is_valid(next));
  ASSERT_EQ(nalloc_run_head_begin_retire(run, stamp, NALLOC_RUN_HEAD_RETURNED),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_run_head_finish_retire(run, stamp), NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_owner_registry_finish_close(owner, token),
            NALLOC_OWNER_REGISTRY_OK);
}

TEST(OwnerRegistry, ConcurrentPublishAndDrainReturnsEveryRunExactlyOnce) {
  constexpr std::size_t producer_count = 8U;
  constexpr std::size_t runs_per_producer = 32U;
  constexpr std::size_t run_count = producer_count * runs_per_producer;
  constexpr std::uint32_t first_page = 2000U;
  nalloc_owner_registry_record *const owner = reset_owner(3U);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 3U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_TRUE(nalloc_test_run_head_record_range_reset(
      0U, static_cast<std::uint32_t>(run_count)));
  std::array<nalloc_run_head_stamp, run_count> stamps{};
  for (std::size_t index = 0U; index < run_count; ++index) {
    ASSERT_EQ(nalloc_run_head_activate(nalloc_test_run_head_record(
                                           static_cast<std::uint32_t>(index)),
                                       token, run_fields(), &stamps[index]),
              NALLOC_RUN_HEAD_OK);
  }

  std::array<std::atomic_uint8_t, run_count> seen{};
  std::atomic_bool start{false};
  std::atomic_size_t producers_done{0U};
  std::atomic_bool failed{false};
  std::atomic_size_t observed{0U};

  auto drain = [&] {
    nalloc_page_id head = nalloc_page_id_invalid();
    if (nalloc_owner_registry_take_returned_runs(owner, token, &head) !=
        NALLOC_OWNER_REGISTRY_OK) {
      failed.store(true, std::memory_order_relaxed);
      return;
    }
    while (nalloc_page_id_is_valid(head)) {
      if (head.value < first_page || head.value >= first_page + run_count) {
        failed.store(true, std::memory_order_relaxed);
        return;
      }
      const std::size_t index = head.value - first_page;
      if (seen[index].fetch_add(1U, std::memory_order_relaxed) != 0U) {
        failed.store(true, std::memory_order_relaxed);
      }
      nalloc_page_id next = nalloc_page_id_invalid();
      if (!nalloc_run_head_returned_next_read(
              nalloc_test_run_head_record(static_cast<std::uint32_t>(index)),
              stamps[index], &next)) {
        failed.store(true, std::memory_order_relaxed);
        return;
      }
      observed.fetch_add(1U, std::memory_order_relaxed);
      head = next;
    }
  };

  std::thread consumer([&] {
    while (!start.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    while (producers_done.load(std::memory_order_acquire) != producer_count) {
      drain();
      std::this_thread::yield();
    }
    while (observed.load(std::memory_order_relaxed) != run_count &&
           !failed.load(std::memory_order_relaxed)) {
      drain();
    }
  });
  std::array<std::thread, producer_count> producers;
  for (std::size_t producer = 0U; producer < producer_count; ++producer) {
    producers[producer] = std::thread([&, producer] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (std::size_t offset = 0U; offset < runs_per_producer; ++offset) {
        const std::size_t index = producer * runs_per_producer + offset;
        if (nalloc_owner_registry_return_run(
                owner, token,
                nalloc_page_id_make(first_page +
                                    static_cast<std::uint32_t>(index)),
                nalloc_test_run_head_record(static_cast<std::uint32_t>(index)),
                stamps[index]) != NALLOC_OWNER_REGISTRY_OK) {
          failed.store(true, std::memory_order_relaxed);
        }
      }
      producers_done.fetch_add(1U, std::memory_order_release);
    });
  }
  start.store(true, std::memory_order_release);
  for (std::thread &producer : producers) {
    producer.join();
  }
  consumer.join();
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  EXPECT_EQ(observed.load(std::memory_order_relaxed), run_count);
  for (const std::atomic_uint8_t &count : seen) {
    EXPECT_EQ(count.load(std::memory_order_relaxed), 1U);
  }
}

TEST(OwnerRegistry, RemoteReturnCoexistsWithAbandonmentAndAdoption) {
  nalloc_owner_registry_record *const owner = reset_owner(4U);
  nalloc_run_head_record *const run = nalloc_test_run_head_record(300U);
  ASSERT_TRUE(nalloc_test_run_head_record_reset(300U));
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 4U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(run, token, run_fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_owner_registry_abandon(owner, token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_return_run(
                owner, token, nalloc_page_id_make(2300U), run, stamp),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_adoption(owner, token),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_page_id head{};
  ASSERT_EQ(nalloc_owner_registry_take_returned_runs(owner, token, &head),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(head.value, 2300U);
  ASSERT_EQ(nalloc_owner_registry_publish_adopted(owner, token),
            NALLOC_OWNER_REGISTRY_OK);
}

TEST(OwnerRegistry, ExhaustionQuarantinesRatherThanWrapping) {
  constexpr std::uint16_t index = 5U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  ASSERT_TRUE(nalloc_test_owner_registry_force_control(
      index, owner_raw(NALLOC_OWNER_REGISTRY_AVAILABLE, 0U, index,
                       NALLOC_OWNER_REGISTRY_GENERATION_MAX)));
  nalloc_owner_token output = nalloc_owner_token_make(123U);
  EXPECT_EQ(nalloc_owner_registry_activate(owner, index, &output),
            NALLOC_OWNER_REGISTRY_GENERATION_EXHAUSTED);
  EXPECT_EQ(output.value, 123U);
  EXPECT_EQ(owner_snapshot(owner).state, NALLOC_OWNER_REGISTRY_QUARANTINED);

  constexpr std::uint16_t queue_index = 6U;
  nalloc_owner_registry_record *const queue_owner = reset_owner(queue_index);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(queue_owner, queue_index, &token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_TRUE(nalloc_test_owner_registry_force_queue(
      queue_index,
      queue_raw(NALLOC_OWNER_REGISTRY_QUEUE_VERSION_MAX, UINT32_MAX)));
  nalloc_run_head_record *const run = nalloc_test_run_head_record(301U);
  ASSERT_TRUE(nalloc_test_run_head_record_reset(301U));
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(run, token, run_fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(nalloc_owner_registry_return_run(
                queue_owner, token, nalloc_page_id_make(2301U), run, stamp),
            NALLOC_OWNER_REGISTRY_QUEUE_EXHAUSTED);
  EXPECT_EQ(nalloc_run_head_quarantine(run, stamp, NALLOC_RUN_HEAD_RETURNING),
            NALLOC_RUN_HEAD_STATE_MISMATCH);
}

TEST(OwnerRegistry, PublisherCountExhaustionDoesNotClaimTheRun) {
  constexpr std::uint16_t index = 10U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  ASSERT_TRUE(nalloc_test_owner_registry_force_control(
      index, owner_raw(NALLOC_OWNER_REGISTRY_ACTIVE,
                       NALLOC_OWNER_REGISTRY_PUBLISHER_MAX, index, 1U)));
  nalloc_owner_token token{};
  ASSERT_TRUE(nalloc_owner_registry_token_make(index, 1U, &token));
  EXPECT_EQ(nalloc_owner_registry_publisher_acquire(owner, token),
            NALLOC_OWNER_REGISTRY_PUBLISHER_EXHAUSTED);

  nalloc_run_head_record *const run = nalloc_test_run_head_record(304U);
  ASSERT_TRUE(nalloc_test_run_head_record_reset(304U));
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(run, token, run_fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(nalloc_owner_registry_return_run(
                owner, token, nalloc_page_id_make(2304U), run, stamp),
            NALLOC_OWNER_REGISTRY_PUBLISHER_EXHAUSTED);
  EXPECT_EQ(nalloc_run_head_begin_retire(run, stamp, NALLOC_RUN_HEAD_LIVE),
            NALLOC_RUN_HEAD_OK);
}

TEST(OwnerRegistry, ActiveOwnerCanQuarantineDetachedCleanupFailure) {
  constexpr std::uint16_t index = 11U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, index, &token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_owner_registry_quarantine_active(owner, token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(owner_snapshot(owner).state, NALLOC_OWNER_REGISTRY_QUARANTINED);
  EXPECT_EQ(nalloc_owner_registry_publisher_acquire(owner, token),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
  EXPECT_EQ(nalloc_owner_registry_quarantine_active(owner, token),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
}

TEST(OwnerRegistry, ActiveQuarantinePreservesPausedPublisherLease) {
  constexpr std::uint16_t index = 12U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, index, &token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_publisher_acquire(owner, token),
            NALLOC_OWNER_REGISTRY_OK);

  EXPECT_EQ(nalloc_owner_registry_quarantine_active(owner, token),
            NALLOC_OWNER_REGISTRY_OK);
  const nalloc_owner_registry_snapshot quarantined = owner_snapshot(owner);
  EXPECT_EQ(quarantined.state, NALLOC_OWNER_REGISTRY_QUARANTINED);
  EXPECT_EQ(quarantined.publisher_count, 1U);
  EXPECT_EQ(nalloc_owner_registry_publisher_acquire(owner, token),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
  EXPECT_EQ(nalloc_owner_registry_publisher_release(owner, token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(owner_snapshot(owner).publisher_count, 0U);
}

TEST(OwnerRegistry, FinalQueueVersionRemainsDrainableAndThenRejectsReturns) {
  constexpr std::uint16_t index = 9U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, index, &token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_TRUE(nalloc_test_owner_registry_force_queue(
      index,
      queue_raw(NALLOC_OWNER_REGISTRY_QUEUE_VERSION_MAX - 1U, UINT32_MAX)));
  nalloc_run_head_record *const run = nalloc_test_run_head_record(302U);
  ASSERT_TRUE(nalloc_test_run_head_record_reset(302U));
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(run, token, run_fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_owner_registry_return_run(
                owner, token, nalloc_page_id_make(2302U), run, stamp),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_page_id first{};
  ASSERT_EQ(nalloc_owner_registry_take_returned_runs(owner, token, &first),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(first.value, 2302U);
  ASSERT_EQ(nalloc_owner_registry_take_returned_runs(owner, token, &first),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_FALSE(nalloc_page_id_is_valid(first));

  nalloc_run_head_record *const rejected = nalloc_test_run_head_record(303U);
  ASSERT_TRUE(nalloc_test_run_head_record_reset(303U));
  nalloc_run_head_stamp rejected_stamp{};
  ASSERT_EQ(
      nalloc_run_head_activate(rejected, token, run_fields(), &rejected_stamp),
      NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(nalloc_owner_registry_return_run(owner, token,
                                             nalloc_page_id_make(2303U),
                                             rejected, rejected_stamp),
            NALLOC_OWNER_REGISTRY_QUEUE_EXHAUSTED);
}

TEST(OwnerRegistry, RejectsInvalidStateAndCorruptionWithoutOutputs) {
  constexpr std::uint16_t index = 8U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  nalloc_owner_token token = nalloc_owner_token_make(55U);
  EXPECT_EQ(nalloc_owner_registry_activate(nullptr, index, &token),
            NALLOC_OWNER_REGISTRY_INVALID);
  EXPECT_EQ(nalloc_owner_registry_activate(owner, index, nullptr),
            NALLOC_OWNER_REGISTRY_INVALID);
  EXPECT_EQ(token.value, 55U);
  EXPECT_FALSE(nalloc_owner_registry_initialize(nullptr));
  EXPECT_FALSE(nalloc_owner_registry_atomics_are_lock_free(nullptr));
  EXPECT_EQ(nalloc_owner_registry_record_for_token(nullptr, 1U, token),
            nullptr);

  ASSERT_TRUE(nalloc_test_owner_registry_force_control(
      index, owner_raw(NALLOC_OWNER_REGISTRY_UNINITIALIZED, 1U, 0U, 0U)));
  EXPECT_FALSE(nalloc_owner_registry_is_canonical(owner));
  EXPECT_FALSE(nalloc_owner_registry_snapshot_read(owner, nullptr));
  EXPECT_EQ(nalloc_owner_registry_activate(owner, index, &token),
            NALLOC_OWNER_REGISTRY_INVALID);
  EXPECT_EQ(token.value, 55U);
}

} // namespace
