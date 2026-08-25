#include <array>
#include <atomic>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/run_head.h"
#include "test-support/run_head_records.h"

namespace {

constexpr std::uint64_t run_raw(nalloc_run_head_state state,
                                std::uint32_t generation, std::uint32_t owner) {
  return static_cast<std::uint64_t>(state) |
         (static_cast<std::uint64_t>(generation) << 3U) |
         (static_cast<std::uint64_t>(owner) << 32U);
}

nalloc_run_head_fields fields(std::uint32_t usable_size = 12000U,
                              std::uint16_t page_count = 3U,
                              std::uint16_t offset = 64U) {
  return {usable_size, page_count, offset,
          0U,          6U,         NALLOC_RUN_HEAD_FLAG_COMMITTED};
}

nalloc_run_head_record *reset(std::uint32_t index) {
  EXPECT_TRUE(nalloc_test_run_head_record_reset(index));
  return nalloc_test_run_head_record(index);
}

nalloc_run_head_snapshot snapshot_of(const nalloc_run_head_record *record) {
  nalloc_run_head_snapshot snapshot{};
  EXPECT_TRUE(nalloc_run_head_snapshot_read(record, &snapshot));
  return snapshot;
}

TEST(RunHead, UsesDensePointerFreeLockFreeRecord) {
  nalloc_run_head_record *const record = reset(0U);
  EXPECT_EQ(nalloc_test_run_head_record_size(), NALLOC_RUN_HEAD_RECORD_BYTES);
  EXPECT_EQ(nalloc_test_run_head_record_alignment(), sizeof(std::uint64_t));
  EXPECT_TRUE(nalloc_run_head_atomic_is_lock_free(record));
  const nalloc_run_head_snapshot snapshot = snapshot_of(record);
  EXPECT_EQ(snapshot.raw, 0U);
  EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_UNINITIALIZED);
  EXPECT_TRUE(nalloc_run_head_is_canonical(record));
}

TEST(RunHead, InitializesCompleteNativePageSizedArrays) {
  constexpr std::uint32_t records_per_4k_page =
      UINT32_C(4096) / NALLOC_RUN_HEAD_RECORD_BYTES;
  ASSERT_TRUE(
      nalloc_test_run_head_record_range_reset(100U, records_per_4k_page));
  for (std::uint32_t index = 100U; index < 100U + records_per_4k_page;
       ++index) {
    EXPECT_EQ(snapshot_of(nalloc_test_run_head_record(index)).state,
              NALLOC_RUN_HEAD_UNINITIALIZED);
  }
  EXPECT_FALSE(nalloc_test_run_head_record_range_reset(
      NALLOC_TEST_RUN_HEAD_RECORD_COUNT - 1U, 2U));
}

TEST(RunHead, PublishesFieldsAndCompletesLocalLifetime) {
  nalloc_run_head_record *const record = reset(1U);
  const nalloc_run_head_fields expected = fields();
  nalloc_run_head_stamp first{};
  ASSERT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(11U),
                                     expected, &first),
            NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(first.owner.value, 11U);
  EXPECT_EQ(first.generation, 1U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_RUN_HEAD_LIVE);

  nalloc_run_head_fields actual{};
  ASSERT_TRUE(nalloc_run_head_fields_read(record, first, NALLOC_RUN_HEAD_LIVE,
                                          &actual));
  EXPECT_EQ(actual.usable_size, expected.usable_size);
  EXPECT_EQ(actual.page_count, expected.page_count);
  EXPECT_EQ(actual.returned_offset, expected.returned_offset);
  EXPECT_EQ(actual.numa_node, expected.numa_node);
  EXPECT_EQ(actual.alignment_shift, expected.alignment_shift);
  EXPECT_EQ(actual.flags, expected.flags);

  ASSERT_EQ(nalloc_run_head_begin_retire(record, first, NALLOC_RUN_HEAD_LIVE),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_run_head_finish_retire(record, first), NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_RUN_HEAD_AVAILABLE);

  nalloc_run_head_stamp second{};
  ASSERT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(12U),
                                     fields(8192U, 2U, 0U), &second),
            NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(second.generation, 2U);
  EXPECT_EQ(nalloc_run_head_begin_retire(record, first, NALLOC_RUN_HEAD_LIVE),
            NALLOC_RUN_HEAD_STATE_MISMATCH);
}

TEST(RunHead, PublishesExternalReturnLinkBeforeOwnerRetirement) {
  nalloc_run_head_record *const record = reset(2U);
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(21U),
                                     fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_run_head_begin_return(record, stamp), NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_RUN_HEAD_RETURNING);
  const nalloc_page_id next = nalloc_page_id_make(902U);
  ASSERT_EQ(nalloc_run_head_publish_returned(record, stamp, next),
            NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_RUN_HEAD_RETURNED);
  nalloc_page_id observed = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_run_head_returned_next_read(record, stamp, &observed));
  EXPECT_EQ(observed.value, next.value);
  ASSERT_EQ(
      nalloc_run_head_begin_retire(record, stamp, NALLOC_RUN_HEAD_RETURNED),
      NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(nalloc_run_head_finish_retire(record, stamp), NALLOC_RUN_HEAD_OK);
}

TEST(RunHead, ResizeExcludesReturnAndPublishesOrAbortsOneShape) {
  nalloc_run_head_record *const record = reset(10U);
  const nalloc_run_head_fields initial = fields(40000U, 10U, 0U);
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(101U),
                                     initial, &stamp),
            NALLOC_RUN_HEAD_OK);

  nalloc_run_head_fields observed{};
  ASSERT_EQ(nalloc_run_head_begin_resize(record, stamp, &observed),
            NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(observed.page_count, initial.page_count);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_RUN_HEAD_INITIALIZING);
  EXPECT_EQ(nalloc_run_head_begin_return(record, stamp),
            NALLOC_RUN_HEAD_STATE_MISMATCH);

  nalloc_run_head_fields grown = initial;
  grown.usable_size = 80000U;
  grown.page_count = 20U;
  ASSERT_EQ(nalloc_run_head_finish_resize(record, stamp, grown),
            NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_RUN_HEAD_LIVE);
  ASSERT_TRUE(nalloc_run_head_fields_read(record, stamp, NALLOC_RUN_HEAD_LIVE,
                                          &observed));
  EXPECT_EQ(observed.usable_size, grown.usable_size);
  EXPECT_EQ(observed.page_count, grown.page_count);

  ASSERT_EQ(nalloc_run_head_begin_resize(record, stamp, &observed),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_run_head_abort_resize(record, stamp), NALLOC_RUN_HEAD_OK);
  ASSERT_TRUE(nalloc_run_head_fields_read(record, stamp, NALLOC_RUN_HEAD_LIVE,
                                          &observed));
  EXPECT_EQ(observed.page_count, grown.page_count);
  EXPECT_EQ(nalloc_run_head_abort_resize(record, stamp),
            NALLOC_RUN_HEAD_STATE_MISMATCH);
}

TEST(RunHead, ExactlyOneConcurrentReturnWins) {
  constexpr std::size_t thread_count = 16U;
  nalloc_run_head_record *const record = reset(3U);
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(31U),
                                     fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  std::array<nalloc_run_head_result, thread_count> results{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      results[thread] = nalloc_run_head_begin_return(record, stamp);
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  std::size_t winners = 0U;
  for (const nalloc_run_head_result result : results) {
    winners += result == NALLOC_RUN_HEAD_OK ? 1U : 0U;
    EXPECT_TRUE(result == NALLOC_RUN_HEAD_OK ||
                result == NALLOC_RUN_HEAD_STATE_MISMATCH);
  }
  EXPECT_EQ(winners, 1U);
  EXPECT_EQ(
      nalloc_run_head_publish_returned(record, stamp, nalloc_page_id_invalid()),
      NALLOC_RUN_HEAD_OK);
}

TEST(RunHead, AcquirePublicationMakesImmutableFieldsVisible) {
  nalloc_run_head_record *const record = reset(4U);
  std::atomic_bool start{false};
  std::atomic_bool failed{false};
  const nalloc_run_head_fields expected =
      fields(UINT32_C(0x12345678), 511U, UINT16_C(0xabcd));
  nalloc_run_head_stamp stamp{};
  std::thread publisher([&] {
    while (!start.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    if (nalloc_run_head_activate(record, nalloc_owner_token_make(41U), expected,
                                 &stamp) != NALLOC_RUN_HEAD_OK) {
      failed.store(true, std::memory_order_relaxed);
    }
  });
  start.store(true, std::memory_order_release);
  nalloc_run_head_snapshot snapshot{};
  do {
    ASSERT_TRUE(nalloc_run_head_snapshot_read(record, &snapshot));
    std::this_thread::yield();
  } while (snapshot.state == NALLOC_RUN_HEAD_UNINITIALIZED ||
           snapshot.state == NALLOC_RUN_HEAD_INITIALIZING);
  publisher.join();
  ASSERT_FALSE(failed.load(std::memory_order_relaxed));
  ASSERT_EQ(snapshot.state, NALLOC_RUN_HEAD_LIVE);
  const nalloc_run_head_stamp observed{snapshot.owner, snapshot.generation};
  nalloc_run_head_fields actual{};
  ASSERT_TRUE(nalloc_run_head_fields_read(record, observed,
                                          NALLOC_RUN_HEAD_LIVE, &actual));
  EXPECT_EQ(actual.usable_size, expected.usable_size);
  EXPECT_EQ(actual.page_count, expected.page_count);
  EXPECT_EQ(actual.returned_offset, expected.returned_offset);
}

TEST(RunHead, MatchesDeterministicLifetimeModel) {
  nalloc_run_head_record *const record = reset(5U);
  std::uint32_t random = UINT32_C(0x8f31a2c7);
  std::uint32_t generation = 0U;
  for (std::size_t operation = 0U; operation < 50000U; ++operation) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    const nalloc_owner_token owner =
        nalloc_owner_token_make((random % UINT32_C(1000)) + UINT32_C(1));
    const nalloc_run_head_fields expected =
        fields(UINT32_C(4096) + random % UINT32_C(100000),
               static_cast<std::uint16_t>(NALLOC_RUN_HEAD_MIN_PAGES +
                                          random % (NALLOC_CHUNK_PAGES - 1U)),
               static_cast<std::uint16_t>(random));
    nalloc_run_head_stamp stamp{};
    ASSERT_EQ(nalloc_run_head_activate(record, owner, expected, &stamp),
              NALLOC_RUN_HEAD_OK);
    ASSERT_EQ(stamp.generation, ++generation);
    if ((random & 1U) == 0U) {
      ASSERT_EQ(
          nalloc_run_head_begin_retire(record, stamp, NALLOC_RUN_HEAD_LIVE),
          NALLOC_RUN_HEAD_OK);
    } else {
      ASSERT_EQ(nalloc_run_head_begin_return(record, stamp),
                NALLOC_RUN_HEAD_OK);
      ASSERT_EQ(nalloc_run_head_publish_returned(record, stamp,
                                                 nalloc_page_id_make(random)),
                NALLOC_RUN_HEAD_OK);
      ASSERT_EQ(
          nalloc_run_head_begin_retire(record, stamp, NALLOC_RUN_HEAD_RETURNED),
          NALLOC_RUN_HEAD_OK);
    }
    ASSERT_EQ(nalloc_run_head_finish_retire(record, stamp), NALLOC_RUN_HEAD_OK);
    ASSERT_TRUE(nalloc_run_head_is_canonical(record));
  }
}

TEST(RunHead, GenerationExhaustionQuarantinesWithoutWrapping) {
  constexpr std::uint32_t index = 6U;
  nalloc_run_head_record *const record = reset(index);
  ASSERT_TRUE(nalloc_test_run_head_force_raw(
      index, run_raw(NALLOC_RUN_HEAD_AVAILABLE, NALLOC_RUN_HEAD_GENERATION_MAX,
                     UINT32_MAX)));
  nalloc_run_head_stamp unchanged{nalloc_owner_token_make(77U), 88U};
  EXPECT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(61U),
                                     fields(), &unchanged),
            NALLOC_RUN_HEAD_GENERATION_EXHAUSTED);
  EXPECT_EQ(unchanged.owner.value, 77U);
  EXPECT_EQ(unchanged.generation, 88U);
  const nalloc_run_head_snapshot snapshot = snapshot_of(record);
  EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_QUARANTINED);
  EXPECT_EQ(snapshot.generation, NALLOC_RUN_HEAD_GENERATION_MAX);
}

TEST(RunHead, QuarantinesOnlyAnExactUncertainTransition) {
  nalloc_run_head_record *const record = reset(8U);
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(81U),
                                     fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_run_head_begin_return(record, stamp), NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(
      nalloc_run_head_quarantine(record, stamp, NALLOC_RUN_HEAD_RETURNING),
      NALLOC_RUN_HEAD_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_RUN_HEAD_QUARANTINED);
  EXPECT_EQ(
      nalloc_run_head_publish_returned(record, stamp, nalloc_page_id_invalid()),
      NALLOC_RUN_HEAD_STATE_MISMATCH);
  EXPECT_EQ(nalloc_run_head_quarantine(record, stamp, NALLOC_RUN_HEAD_LIVE),
            NALLOC_RUN_HEAD_INVALID);
}

TEST(RunHead, ExclusivePublisherRewritesThenQuarantinesReturnedLink) {
  nalloc_run_head_record *const record = reset(9U);
  nalloc_run_head_stamp stamp{};
  ASSERT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(91U),
                                     fields(), &stamp),
            NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(nalloc_run_head_begin_return(record, stamp), NALLOC_RUN_HEAD_OK);
  ASSERT_EQ(
      nalloc_run_head_publish_returned(record, stamp, nalloc_page_id_make(1U)),
      NALLOC_RUN_HEAD_OK);
  ASSERT_TRUE(nalloc_run_head_returned_next_update(record, stamp,
                                                   nalloc_page_id_make(2U)));
  nalloc_page_id next{};
  ASSERT_TRUE(nalloc_run_head_returned_next_read(record, stamp, &next));
  EXPECT_EQ(next.value, 2U);
  ASSERT_EQ(nalloc_run_head_quarantine(record, stamp, NALLOC_RUN_HEAD_RETURNED),
            NALLOC_RUN_HEAD_OK);
}

TEST(RunHead, RejectsInvalidCorruptAndStaleOperationsWithoutOutputs) {
  constexpr std::uint32_t index = 7U;
  nalloc_run_head_record *const record = reset(index);
  nalloc_run_head_stamp output{nalloc_owner_token_make(71U), 72U};
  EXPECT_EQ(nalloc_run_head_activate(nullptr, nalloc_owner_token_make(1U),
                                     fields(), &output),
            NALLOC_RUN_HEAD_INVALID);
  EXPECT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_invalid(),
                                     fields(), &output),
            NALLOC_RUN_HEAD_INVALID);
  EXPECT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(1U),
                                     fields(0U), &output),
            NALLOC_RUN_HEAD_INVALID);
  nalloc_run_head_fields invalid = fields();
  invalid.page_count =
      static_cast<std::uint16_t>(NALLOC_CHUNK_PAGES + UINT32_C(1));
  EXPECT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(1U),
                                     invalid, &output),
            NALLOC_RUN_HEAD_INVALID);
  invalid = fields();
  invalid.page_count = NALLOC_RUN_HEAD_MIN_PAGES - UINT16_C(1);
  EXPECT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(1U),
                                     invalid, &output),
            NALLOC_RUN_HEAD_INVALID);
  invalid = fields();
  invalid.numa_node = NALLOC_RUN_HEAD_NUMA_NODE_INVALID;
  EXPECT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(1U),
                                     invalid, &output),
            NALLOC_RUN_HEAD_INVALID);
  invalid = fields();
  invalid.flags = UINT8_C(0x80);
  EXPECT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(1U),
                                     invalid, &output),
            NALLOC_RUN_HEAD_INVALID);
  EXPECT_EQ(output.owner.value, 71U);
  EXPECT_EQ(output.generation, 72U);
  EXPECT_FALSE(nalloc_run_head_initialize(nullptr));
  EXPECT_FALSE(nalloc_run_head_array_initialize(nullptr, 1U));
  EXPECT_FALSE(nalloc_run_head_atomic_is_lock_free(nullptr));
  EXPECT_FALSE(nalloc_run_head_snapshot_read(nullptr, nullptr));

  constexpr std::array<std::uint64_t, 4> corrupt{
      run_raw(NALLOC_RUN_HEAD_UNINITIALIZED, 1U, 0U),
      run_raw(NALLOC_RUN_HEAD_LIVE, 0U, 1U),
      run_raw(NALLOC_RUN_HEAD_AVAILABLE, 1U, 1U),
      run_raw(NALLOC_RUN_HEAD_RETURNED, 1U, UINT32_MAX),
  };
  for (const std::uint64_t raw : corrupt) {
    ASSERT_TRUE(nalloc_test_run_head_force_raw(index, raw));
    EXPECT_FALSE(nalloc_run_head_is_canonical(record));
    EXPECT_EQ(nalloc_run_head_activate(record, nalloc_owner_token_make(2U),
                                       fields(), &output),
              NALLOC_RUN_HEAD_INVALID);
    EXPECT_EQ(output.owner.value, 71U);
    EXPECT_EQ(output.generation, 72U);
  }
}

} // namespace
