#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/large_head.h"
#include "test-support/large_head_records.h"

namespace {

nalloc_large_head_record *reset(std::uint32_t index) {
  EXPECT_TRUE(nalloc_test_large_head_record_reset(index));
  return nalloc_test_large_head_record(index);
}

nalloc_large_head_fields
fields(std::uint32_t requested_size = 200000U,
       std::uint8_t flags = NALLOC_LARGE_HEAD_FLAG_COMMITTED |
                            NALLOC_LARGE_HEAD_FLAG_ZEROED) {
  return {requested_size,
          (requested_size + NALLOC_LARGE_ZONE_PAGE_BYTES - 1U) /
              NALLOC_LARGE_ZONE_PAGE_BYTES,
          0U,
          16U,
          nalloc_large_zone_id_make(0U),
          flags,
          {0U, 0U, 0U}};
}

nalloc_large_head_physical retained(std::uint32_t pages) {
  return {pages, 0U, NALLOC_LARGE_HEAD_FLAG_COMMITTED, 0U};
}

nalloc_large_head_snapshot snapshot_of(const nalloc_large_head_record *record) {
  nalloc_large_head_snapshot snapshot{};
  EXPECT_TRUE(nalloc_large_head_snapshot_read(record, &snapshot));
  return snapshot;
}

TEST(LargeHead, UsesDensePointerFreeLockFreeRecords) {
  nalloc_large_head_record *const record = reset(0U);
  EXPECT_EQ(nalloc_test_large_head_record_size(),
            NALLOC_LARGE_HEAD_RECORD_BYTES);
  EXPECT_EQ(nalloc_test_large_head_record_alignment(), sizeof(std::uint64_t));
  EXPECT_TRUE(nalloc_large_head_atomic_is_lock_free(record));
  EXPECT_EQ(sizeof(nalloc_large_head_physical), 8U);
  EXPECT_EQ(sizeof(nalloc_large_head_fields), 16U);
  EXPECT_EQ(sizeof(nalloc_large_head_stamp), 8U);
  const nalloc_large_head_snapshot unused = snapshot_of(record);
  EXPECT_EQ(unused.state, NALLOC_LARGE_HEAD_UNINITIALIZED);
  EXPECT_EQ(nalloc_large_head_snapshot_committed_pages(unused), 0U);
  EXPECT_TRUE(nalloc_large_head_is_canonical(record));

  constexpr std::uint32_t records_per_page =
      UINT32_C(4096) / NALLOC_LARGE_HEAD_RECORD_BYTES;
  EXPECT_TRUE(
      nalloc_test_large_head_record_range_reset(100U, records_per_page));
  EXPECT_FALSE(nalloc_test_large_head_record_range_reset(
      NALLOC_TEST_LARGE_HEAD_RECORD_COUNT - 1U, 2U));

  ASSERT_TRUE(nalloc_test_large_head_force_available(
      10U, 1U,
      nalloc_large_zone_id_make(
          static_cast<std::uint8_t>(NALLOC_LARGE_ZONE_COUNT - 1U)),
      retained(NALLOC_LARGE_HEAD_COMMITTED_PAGE_MAX)));
  const nalloc_large_head_snapshot maximum =
      snapshot_of(nalloc_test_large_head_record(10U));
  EXPECT_EQ(nalloc_large_head_snapshot_committed_pages(maximum),
            NALLOC_LARGE_HEAD_COMMITTED_PAGE_MAX);
  EXPECT_TRUE(
      nalloc_large_head_is_canonical(nalloc_test_large_head_record(10U)));
}

TEST(LargeHead, PublishesRetiresAndReusesRetainedPhysicalState) {
  nalloc_large_head_record *const record = reset(1U);
  nalloc_large_head_physical prior{99U, 99U, 99U, 99U};
  nalloc_large_head_stamp first{
      99U, nalloc_large_zone_id_make(9U), {9U, 9U, 9U}};
  ASSERT_EQ(nalloc_large_head_begin_activate(
                record, nalloc_large_zone_id_make(0U), &prior, &first),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(prior.committed_pages, 0U);
  EXPECT_EQ(first.generation, 1U);
  EXPECT_EQ(first.zone.value, 0U);
  nalloc_large_head_snapshot snapshot = snapshot_of(record);
  EXPECT_EQ(snapshot.state, NALLOC_LARGE_HEAD_INITIALIZING);
  EXPECT_EQ(nalloc_large_head_snapshot_committed_pages(snapshot), 0U);

  const nalloc_large_head_fields expected = fields();
  ASSERT_EQ(nalloc_large_head_publish_live(record, first, expected),
            NALLOC_LARGE_HEAD_OK);
  snapshot = snapshot_of(record);
  EXPECT_EQ(snapshot.state, NALLOC_LARGE_HEAD_LIVE);
  EXPECT_EQ(nalloc_large_head_snapshot_committed_pages(snapshot),
            expected.committed_pages);

  nalloc_large_head_fields actual{};
  nalloc_large_head_stamp retiring{};
  ASSERT_EQ(nalloc_large_head_begin_retire(record, &actual, &retiring),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(actual.requested_size, expected.requested_size);
  EXPECT_EQ(actual.committed_pages, expected.committed_pages);
  EXPECT_EQ(actual.alignment_shift, expected.alignment_shift);
  EXPECT_EQ(retiring.generation, first.generation);
  ASSERT_EQ(nalloc_large_head_finish_retire(record, retiring,
                                            retained(actual.committed_pages)),
            NALLOC_LARGE_HEAD_OK);
  const nalloc_large_head_snapshot available = snapshot_of(record);
  EXPECT_EQ(available.state, NALLOC_LARGE_HEAD_AVAILABLE);
  EXPECT_EQ(nalloc_large_head_snapshot_committed_pages(available),
            actual.committed_pages);
  nalloc_large_head_physical physical{};
  ASSERT_TRUE(nalloc_large_head_physical_read(record, available, &physical));
  EXPECT_EQ(physical.committed_pages, actual.committed_pages);
  EXPECT_EQ(physical.flags, NALLOC_LARGE_HEAD_FLAG_COMMITTED);

  nalloc_large_head_physical observed{};
  nalloc_large_head_stamp second{};
  ASSERT_EQ(nalloc_large_head_begin_activate(
                record, nalloc_large_zone_id_make(0U), &observed, &second),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(second.generation, 2U);
  EXPECT_EQ(observed.committed_pages, expected.committed_pages);
  EXPECT_EQ(observed.flags, NALLOC_LARGE_HEAD_FLAG_COMMITTED);
  nalloc_large_head_fields smaller =
      fields(NALLOC_LARGE_ZONE_PAGE_BYTES, NALLOC_LARGE_HEAD_FLAG_COMMITTED);
  smaller.committed_pages = observed.committed_pages;
  ASSERT_EQ(nalloc_large_head_publish_live(record, second, smaller),
            NALLOC_LARGE_HEAD_OK);
  physical = {99U, 99U, 99U, 99U};
  EXPECT_FALSE(
      nalloc_large_head_physical_read(record, snapshot_of(record), &physical));
  EXPECT_EQ(physical.committed_pages, 99U);
  ASSERT_EQ(nalloc_large_head_begin_retire(record, &actual, &retiring),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(actual.requested_size, NALLOC_LARGE_ZONE_PAGE_BYTES);
  EXPECT_EQ(actual.committed_pages, expected.committed_pages);
  EXPECT_EQ(nalloc_large_head_finish_retire(record, retiring, observed),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_TRUE(nalloc_large_head_is_canonical(record));
}

TEST(LargeHead, ExactlyOneConcurrentFreeClaimsRetirement) {
  constexpr std::size_t thread_count = 16U;
  nalloc_large_head_record *const record = reset(2U);
  nalloc_large_head_physical prior{};
  nalloc_large_head_stamp activation{};
  ASSERT_EQ(nalloc_large_head_begin_activate(
                record, nalloc_large_zone_id_make(0U), &prior, &activation),
            NALLOC_LARGE_HEAD_OK);
  ASSERT_EQ(nalloc_large_head_publish_live(record, activation, fields()),
            NALLOC_LARGE_HEAD_OK);

  std::array<nalloc_large_head_result, thread_count> results{};
  std::array<nalloc_large_head_fields, thread_count> observed{};
  std::array<nalloc_large_head_stamp, thread_count> stamps{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      results[thread] = nalloc_large_head_begin_retire(
          record, &observed[thread], &stamps[thread]);
    });
  }
  for (auto &thread : threads) {
    thread.join();
  }
  std::size_t winners = 0U;
  std::size_t winner = 0U;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    if (results[thread] == NALLOC_LARGE_HEAD_OK) {
      ++winners;
      winner = thread;
    } else {
      EXPECT_EQ(results[thread], NALLOC_LARGE_HEAD_STATE_MISMATCH);
    }
  }
  ASSERT_EQ(winners, 1U);
  EXPECT_EQ(observed[winner].requested_size, fields().requested_size);
  EXPECT_EQ(
      nalloc_large_head_finish_retire(
          record, stamps[winner], retained(observed[winner].committed_pages)),
      NALLOC_LARGE_HEAD_OK);
}

TEST(LargeHead, AcquireRetirementObservesPublishedFields) {
  nalloc_large_head_record *const record = reset(3U);
  std::atomic_bool start{false};
  std::atomic_bool failed{false};
  const nalloc_large_head_fields expected = fields(UINT32_C(0x3fff1));
  std::thread publisher([&] {
    while (!start.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    nalloc_large_head_physical prior{};
    nalloc_large_head_stamp stamp{};
    if (nalloc_large_head_begin_activate(record, nalloc_large_zone_id_make(0U),
                                         &prior,
                                         &stamp) != NALLOC_LARGE_HEAD_OK ||
        nalloc_large_head_publish_live(record, stamp, expected) !=
            NALLOC_LARGE_HEAD_OK) {
      failed.store(true, std::memory_order_relaxed);
    }
  });
  start.store(true, std::memory_order_release);
  nalloc_large_head_snapshot snapshot{};
  do {
    ASSERT_TRUE(nalloc_large_head_snapshot_read(record, &snapshot));
    std::this_thread::yield();
  } while (snapshot.state == NALLOC_LARGE_HEAD_UNINITIALIZED ||
           snapshot.state == NALLOC_LARGE_HEAD_INITIALIZING);
  publisher.join();
  ASSERT_FALSE(failed.load(std::memory_order_relaxed));
  nalloc_large_head_fields actual{};
  nalloc_large_head_stamp stamp{};
  ASSERT_EQ(nalloc_large_head_begin_retire(record, &actual, &stamp),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(actual.requested_size, expected.requested_size);
  EXPECT_EQ(actual.committed_pages, expected.committed_pages);
}

TEST(LargeHead, MatchesDeterministicRetainedStateModel) {
  nalloc_large_head_record *const record = reset(4U);
  std::uint32_t random = UINT32_C(0x62d3a91f);
  nalloc_large_head_physical expected_prior{};
  for (std::uint32_t generation = 1U; generation <= 20000U; ++generation) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    const std::uint32_t requested =
        UINT32_C(1) + random % NALLOC_LARGE_ZONE_MIN_BYTES;
    nalloc_large_head_physical prior{};
    nalloc_large_head_stamp activation{};
    ASSERT_EQ(nalloc_large_head_begin_activate(
                  record, nalloc_large_zone_id_make(0U), &prior, &activation),
              NALLOC_LARGE_HEAD_OK);
    EXPECT_EQ(activation.generation, generation);
    EXPECT_EQ(prior.committed_pages, expected_prior.committed_pages);
    EXPECT_EQ(prior.flags, expected_prior.flags);

    const nalloc_large_head_fields live = fields(requested);
    ASSERT_EQ(nalloc_large_head_publish_live(record, activation, live),
              NALLOC_LARGE_HEAD_OK);
    nalloc_large_head_fields observed{};
    nalloc_large_head_stamp retiring{};
    ASSERT_EQ(nalloc_large_head_begin_retire(record, &observed, &retiring),
              NALLOC_LARGE_HEAD_OK);
    expected_prior = (random & 1U) != 0U ? retained(observed.committed_pages)
                                         : nalloc_large_head_physical{};
    ASSERT_EQ(nalloc_large_head_finish_retire(record, retiring, expected_prior),
              NALLOC_LARGE_HEAD_OK);
    ASSERT_TRUE(nalloc_large_head_is_canonical(record));
  }
}

TEST(LargeHead, QuarantinesGenerationExhaustionAndUncertainWork) {
  nalloc_large_head_record *const exhausted = reset(5U);
  ASSERT_TRUE(nalloc_test_large_head_force_available(
      5U, NALLOC_LARGE_HEAD_GENERATION_MAX, nalloc_large_zone_id_make(0U),
      retained(1U)));
  nalloc_large_head_physical unchanged{9U, 9U, 9U, 9U};
  nalloc_large_head_stamp unchanged_stamp{
      9U, nalloc_large_zone_id_make(9U), {9U, 9U, 9U}};
  EXPECT_EQ(nalloc_large_head_begin_activate(exhausted,
                                             nalloc_large_zone_id_make(0U),
                                             &unchanged, &unchanged_stamp),
            NALLOC_LARGE_HEAD_GENERATION_EXHAUSTED);
  EXPECT_EQ(unchanged.committed_pages, 9U);
  EXPECT_EQ(unchanged_stamp.generation, 9U);
  EXPECT_EQ(snapshot_of(exhausted).state, NALLOC_LARGE_HEAD_QUARANTINED);
  EXPECT_EQ(nalloc_large_head_snapshot_committed_pages(snapshot_of(exhausted)),
            1U);

  nalloc_large_head_record *const uncertain = reset(6U);
  nalloc_large_head_physical prior{};
  nalloc_large_head_stamp stamp{};
  ASSERT_EQ(nalloc_large_head_begin_activate(
                uncertain, nalloc_large_zone_id_make(0U), &prior, &stamp),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(nalloc_large_head_quarantine(uncertain, stamp,
                                         NALLOC_LARGE_HEAD_INITIALIZING),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(snapshot_of(uncertain).state, NALLOC_LARGE_HEAD_QUARANTINED);
  EXPECT_EQ(nalloc_large_head_snapshot_committed_pages(snapshot_of(uncertain)),
            nalloc_large_zone_records[0].usable_pages);
  EXPECT_EQ(nalloc_large_head_abort_activate(uncertain, stamp, prior),
            NALLOC_LARGE_HEAD_STATE_MISMATCH);
}

TEST(LargeHead, AvailableHeadCanBeQuarantinedAfterPoolPublicationFailure) {
  nalloc_large_head_record *const record = reset(9U);
  nalloc_large_head_physical prior{};
  nalloc_large_head_stamp stamp{};
  ASSERT_EQ(nalloc_large_head_begin_activate(
                record, nalloc_large_zone_id_make(0U), &prior, &stamp),
            NALLOC_LARGE_HEAD_OK);
  ASSERT_EQ(nalloc_large_head_abort_activate(record, stamp, retained(1U)),
            NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(
      nalloc_large_head_quarantine(record, stamp, NALLOC_LARGE_HEAD_AVAILABLE),
      NALLOC_LARGE_HEAD_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_LARGE_HEAD_QUARANTINED);
  EXPECT_EQ(nalloc_large_head_snapshot_committed_pages(snapshot_of(record)),
            1U);
}

TEST(LargeHead, RejectsInvalidAndCorruptStateWithoutPublishingOutputs) {
  nalloc_large_head_record *const record = reset(7U);
  nalloc_large_head_physical prior{9U, 9U, 9U, 9U};
  nalloc_large_head_stamp stamp{
      9U, nalloc_large_zone_id_make(9U), {9U, 9U, 9U}};
  EXPECT_EQ(nalloc_large_head_begin_activate(
                record, nalloc_large_zone_id_invalid(), &prior, &stamp),
            NALLOC_LARGE_HEAD_INVALID);
  EXPECT_EQ(prior.committed_pages, 9U);
  EXPECT_EQ(stamp.generation, 9U);

  ASSERT_EQ(nalloc_large_head_begin_activate(
                record, nalloc_large_zone_id_make(0U), &prior, &stamp),
            NALLOC_LARGE_HEAD_OK);
  nalloc_large_head_fields invalid = fields();
  invalid.committed_pages = 1U;
  EXPECT_EQ(nalloc_large_head_publish_live(record, stamp, invalid),
            NALLOC_LARGE_HEAD_INVALID);
  EXPECT_EQ(nalloc_large_head_abort_activate(record, stamp, prior),
            NALLOC_LARGE_HEAD_OK);

  ASSERT_EQ(nalloc_large_head_begin_activate(
                record, nalloc_large_zone_id_make(0U), &prior, &stamp),
            NALLOC_LARGE_HEAD_OK);
  ASSERT_EQ(nalloc_large_head_publish_live(record, stamp, fields()),
            NALLOC_LARGE_HEAD_OK);
  ASSERT_TRUE(nalloc_test_large_head_corrupt_requested_size(record, 0U));
  nalloc_large_head_fields unchanged_fields = fields(12345U);
  nalloc_large_head_stamp unchanged_retire{
      9U, nalloc_large_zone_id_make(9U), {9U, 9U, 9U}};
  EXPECT_EQ(nalloc_large_head_begin_retire(record, &unchanged_fields,
                                           &unchanged_retire),
            NALLOC_LARGE_HEAD_INVALID);
  EXPECT_EQ(unchanged_fields.requested_size, 12345U);
  EXPECT_EQ(unchanged_retire.generation, 9U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_LARGE_HEAD_QUARANTINED);

  nalloc_large_head_record *const corrupt_available = reset(8U);
  ASSERT_TRUE(nalloc_test_large_head_force_available(
      8U, 7U, nalloc_large_zone_id_make(0U), retained(1U)));
  ASSERT_TRUE(
      nalloc_test_large_head_corrupt_requested_size(corrupt_available, 1U));
  prior = {9U, 9U, 9U, 9U};
  stamp = {9U, nalloc_large_zone_id_make(9U), {9U, 9U, 9U}};
  EXPECT_EQ(nalloc_large_head_begin_activate(corrupt_available,
                                             nalloc_large_zone_id_make(0U),
                                             &prior, &stamp),
            NALLOC_LARGE_HEAD_INVALID);
  EXPECT_EQ(prior.committed_pages, 9U);
  EXPECT_EQ(stamp.generation, 9U);
  EXPECT_EQ(snapshot_of(corrupt_available).state,
            NALLOC_LARGE_HEAD_QUARANTINED);
}

} // namespace
