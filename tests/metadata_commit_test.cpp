#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/metadata_commit.h"
#include "test-support/metadata_commit_records.h"

namespace {

constexpr std::uint64_t metadata_raw(std::uint8_t state,
                                     std::uint32_t generation,
                                     std::uint32_t owner) {
  return state | (static_cast<std::uint64_t>(generation) << 3U) |
         (static_cast<std::uint64_t>(owner) << 32U);
}

nalloc_metadata_commit_record *reset_record(std::uint32_t index) {
  EXPECT_TRUE(nalloc_test_metadata_commit_record_reset(index));
  return nalloc_test_metadata_commit_record(index);
}

nalloc_metadata_commit_snapshot
snapshot_of(nalloc_metadata_commit_record *record) {
  nalloc_metadata_commit_snapshot snapshot{};
  EXPECT_TRUE(nalloc_metadata_commit_snapshot_read(record, &snapshot));
  return snapshot;
}

TEST(MetadataCommit, UsesOneDenseLockFreeWordWithCanonicalZeroState) {
  nalloc_metadata_commit_record *const record = reset_record(0U);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(nalloc_test_metadata_commit_record_size(),
            NALLOC_METADATA_COMMIT_RECORD_BYTES);
  EXPECT_EQ(nalloc_test_metadata_commit_record_alignment(),
            sizeof(std::uint64_t));
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(record) % sizeof(std::uint64_t),
            0U);
  EXPECT_TRUE(nalloc_metadata_commit_atomic_is_lock_free(record));
  EXPECT_TRUE(nalloc_metadata_commit_is_canonical(record));

  const nalloc_metadata_commit_snapshot snapshot = snapshot_of(record);
  EXPECT_EQ(snapshot.raw, 0U);
  EXPECT_EQ(snapshot.state, NALLOC_METADATA_UNCOMMITTED);
  EXPECT_EQ(snapshot.generation, 0U);
  EXPECT_FALSE(nalloc_owner_token_is_valid(snapshot.owner));
}

TEST(MetadataCommit, InitializesDenseCommittedRecordArraysCanonically) {
  nalloc_metadata_commit_record *const records =
      nalloc_test_metadata_commit_record(240U);
  ASSERT_NE(records, nullptr);
  ASSERT_TRUE(nalloc_metadata_commit_array_initialize(records, 8U));
  for (std::uint32_t index = 240U; index < 248U; ++index) {
    nalloc_metadata_commit_record *const record =
        nalloc_test_metadata_commit_record(index);
    ASSERT_NE(record, nullptr);
    EXPECT_TRUE(nalloc_metadata_commit_is_canonical(record));
    EXPECT_EQ(snapshot_of(record).raw, 0U);
  }
  EXPECT_FALSE(nalloc_metadata_commit_array_initialize(nullptr, 8U));
  EXPECT_FALSE(nalloc_metadata_commit_array_initialize(records, 0U));
}

TEST(MetadataCommit, PublishesOnlyTheMatchingCommitOwner) {
  nalloc_metadata_commit_record *const record = reset_record(1U);
  nalloc_metadata_commit_stamp stamp{};
  ASSERT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(11U), &stamp),
            NALLOC_METADATA_COMMIT_ACQUIRED);
  EXPECT_EQ(stamp.owner.value, 11U);
  EXPECT_EQ(stamp.generation, 1U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_COMMITTING);

  nalloc_metadata_commit_stamp ignored{nalloc_owner_token_make(99U), 99U};
  EXPECT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(12U), &ignored),
            NALLOC_METADATA_COMMIT_SKIP);
  EXPECT_EQ(ignored.owner.value, 99U);
  EXPECT_EQ(ignored.generation, 99U);

  const nalloc_metadata_commit_stamp stale{nalloc_owner_token_make(12U), 1U};
  EXPECT_EQ(nalloc_metadata_commit_publish(record, stale),
            NALLOC_METADATA_COMMIT_STATE_MISMATCH);
  ASSERT_EQ(nalloc_metadata_commit_publish(record, stamp),
            NALLOC_METADATA_COMMIT_OK);
  const nalloc_metadata_commit_snapshot committed = snapshot_of(record);
  EXPECT_EQ(committed.state, NALLOC_METADATA_COMMITTED);
  EXPECT_EQ(committed.generation, 1U);
  EXPECT_FALSE(nalloc_owner_token_is_valid(committed.owner));
  EXPECT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(13U), &ignored),
            NALLOC_METADATA_COMMIT_READY);
}

TEST(MetadataCommit, MakesRetryPossibleOnlyAfterCompletedRollback) {
  nalloc_metadata_commit_record *const record = reset_record(2U);
  nalloc_metadata_commit_stamp first{};
  ASSERT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(21U), &first),
            NALLOC_METADATA_COMMIT_ACQUIRED);
  ASSERT_EQ(nalloc_metadata_commit_begin_rollback(record, first),
            NALLOC_METADATA_COMMIT_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_ROLLING_BACK);

  nalloc_metadata_commit_stamp ignored{};
  EXPECT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(22U), &ignored),
            NALLOC_METADATA_COMMIT_SKIP);
  ASSERT_EQ(nalloc_metadata_commit_finish_rollback(record, first),
            NALLOC_METADATA_COMMIT_OK);

  const nalloc_metadata_commit_snapshot uncommitted = snapshot_of(record);
  EXPECT_EQ(uncommitted.state, NALLOC_METADATA_UNCOMMITTED);
  EXPECT_EQ(uncommitted.generation, 1U);
  EXPECT_FALSE(nalloc_owner_token_is_valid(uncommitted.owner));

  nalloc_metadata_commit_stamp second{};
  ASSERT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(22U), &second),
            NALLOC_METADATA_COMMIT_ACQUIRED);
  EXPECT_EQ(second.generation, 2U);
  EXPECT_EQ(nalloc_metadata_commit_abort_unstarted(record, second),
            NALLOC_METADATA_COMMIT_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_UNCOMMITTED);
}

TEST(MetadataCommit, MatchesDeterministicIndependentRetryModel) {
  constexpr std::size_t operation_count = 50000U;
  nalloc_metadata_commit_record *const record = reset_record(11U);
  nalloc_metadata_commit_state state = NALLOC_METADATA_UNCOMMITTED;
  nalloc_metadata_commit_stamp stamp{};
  std::uint32_t generation = 0U;
  std::uint32_t random = UINT32_C(0x9e3779b9);

  for (std::size_t operation = 0U; operation < operation_count; ++operation) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    switch (state) {
    case NALLOC_METADATA_UNCOMMITTED: {
      nalloc_metadata_commit_stamp next{};
      std::uint32_t owner = random;
      if (owner == UINT32_MAX) {
        owner = 0U;
      }
      ASSERT_EQ(nalloc_metadata_commit_try_begin(
                    record, nalloc_owner_token_make(owner), &next),
                NALLOC_METADATA_COMMIT_ACQUIRED);
      stamp = next;
      ++generation;
      state = NALLOC_METADATA_COMMITTING;
      break;
    }
    case NALLOC_METADATA_COMMITTING:
      if ((random & 3U) == 0U) {
        ASSERT_EQ(nalloc_metadata_commit_begin_rollback(record, stamp),
                  NALLOC_METADATA_COMMIT_OK);
        state = NALLOC_METADATA_ROLLING_BACK;
      } else if ((random & 3U) == 1U) {
        nalloc_metadata_commit_stamp next{};
        std::uint32_t owner = random ^ UINT32_C(0x80000000);
        if (owner == UINT32_MAX || owner == stamp.owner.value) {
          owner = 0U;
        }
        if (owner == stamp.owner.value) {
          owner = 1U;
        }
        ASSERT_EQ(nalloc_metadata_commit_try_recover(
                      record, stamp, nalloc_owner_token_make(owner), &next),
                  NALLOC_METADATA_COMMIT_ACQUIRED);
        stamp = next;
        ++generation;
      } else {
        ASSERT_EQ(nalloc_metadata_commit_abort_unstarted(record, stamp),
                  NALLOC_METADATA_COMMIT_OK);
        state = NALLOC_METADATA_UNCOMMITTED;
      }
      break;
    case NALLOC_METADATA_ROLLING_BACK:
      ASSERT_EQ(nalloc_metadata_commit_finish_rollback(record, stamp),
                NALLOC_METADATA_COMMIT_OK);
      state = NALLOC_METADATA_UNCOMMITTED;
      break;
    default:
      FAIL() << "unexpected retry-model state";
    }

    const nalloc_metadata_commit_snapshot snapshot = snapshot_of(record);
    ASSERT_EQ(snapshot.state, state);
    ASSERT_EQ(snapshot.generation, generation);
    if (state == NALLOC_METADATA_UNCOMMITTED) {
      EXPECT_FALSE(nalloc_owner_token_is_valid(snapshot.owner));
    } else {
      EXPECT_EQ(snapshot.owner.value, stamp.owner.value);
    }
    ASSERT_TRUE(nalloc_metadata_commit_is_canonical(record));
  }
}

TEST(MetadataCommit, QuarantinesUncertainCommitOrRollbackPermanently) {
  constexpr std::array<nalloc_metadata_commit_state, 2> scenarios = {
      NALLOC_METADATA_COMMITTING, NALLOC_METADATA_ROLLING_BACK};
  for (const nalloc_metadata_commit_state scenario : scenarios) {
    const std::uint32_t index =
        scenario == NALLOC_METADATA_COMMITTING ? 3U : 4U;
    nalloc_metadata_commit_record *const record = reset_record(index);
    nalloc_metadata_commit_stamp stamp{};
    ASSERT_EQ(nalloc_metadata_commit_try_begin(
                  record, nalloc_owner_token_make(index), &stamp),
              NALLOC_METADATA_COMMIT_ACQUIRED);
    if (scenario == NALLOC_METADATA_ROLLING_BACK) {
      ASSERT_EQ(nalloc_metadata_commit_begin_rollback(record, stamp),
                NALLOC_METADATA_COMMIT_OK);
    }
    ASSERT_EQ(nalloc_metadata_commit_quarantine(record, stamp, scenario),
              NALLOC_METADATA_COMMIT_OK);
    EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_QUARANTINED);

    nalloc_metadata_commit_stamp ignored{};
    EXPECT_EQ(nalloc_metadata_commit_try_begin(
                  record, nalloc_owner_token_make(44U), &ignored),
              NALLOC_METADATA_COMMIT_QUARANTINED);
    EXPECT_EQ(nalloc_metadata_commit_abort_unstarted(record, stamp),
              NALLOC_METADATA_COMMIT_STATE_MISMATCH);
  }
}

TEST(MetadataCommit, ExactlyOneContenderOwnsCommitAndOthersSkip) {
  constexpr std::size_t thread_count = 16U;
  nalloc_metadata_commit_record *const record = reset_record(5U);
  std::array<nalloc_metadata_commit_try_result, thread_count> results{};
  std::array<nalloc_metadata_commit_stamp, thread_count> stamps{};
  std::array<std::thread, thread_count> threads;
  std::atomic<std::size_t> ready{0U};
  std::atomic<bool> start{false};

  for (std::size_t index = 0U; index < thread_count; ++index) {
    threads[index] = std::thread([&, index] {
      ready.fetch_add(1U, std::memory_order_relaxed);
      while (!start.load(std::memory_order_acquire)) {
      }
      results[index] = nalloc_metadata_commit_try_begin(
          record,
          nalloc_owner_token_make(static_cast<std::uint32_t>(index + 1U)),
          &stamps[index]);
    });
  }
  while (ready.load(std::memory_order_acquire) != thread_count) {
  }
  start.store(true, std::memory_order_release);
  for (auto &thread : threads) {
    thread.join();
  }

  std::size_t acquired = 0U;
  std::size_t skipped = 0U;
  for (const auto result : results) {
    acquired += result == NALLOC_METADATA_COMMIT_ACQUIRED ? 1U : 0U;
    skipped += result == NALLOC_METADATA_COMMIT_SKIP ? 1U : 0U;
  }
  EXPECT_EQ(acquired, 1U);
  EXPECT_EQ(skipped, thread_count - 1U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_COMMITTING);
}

TEST(MetadataCommit, StalledCommitDoesNotPreventIndependentUnitProgress) {
  nalloc_metadata_commit_record *const stalled = reset_record(6U);
  nalloc_metadata_commit_record *const independent = reset_record(7U);
  nalloc_metadata_commit_stamp stalled_stamp{};
  ASSERT_EQ(nalloc_metadata_commit_try_begin(
                stalled, nalloc_owner_token_make(51U), &stalled_stamp),
            NALLOC_METADATA_COMMIT_ACQUIRED);

  std::atomic<bool> completed{false};
  std::thread other([&] {
    nalloc_metadata_commit_stamp ignored{};
    EXPECT_EQ(nalloc_metadata_commit_try_begin(
                  stalled, nalloc_owner_token_make(52U), &ignored),
              NALLOC_METADATA_COMMIT_SKIP);
    nalloc_metadata_commit_stamp independent_stamp{};
    EXPECT_EQ(nalloc_metadata_commit_try_begin(independent,
                                               nalloc_owner_token_make(52U),
                                               &independent_stamp),
              NALLOC_METADATA_COMMIT_ACQUIRED);
    EXPECT_EQ(nalloc_metadata_commit_publish(independent, independent_stamp),
              NALLOC_METADATA_COMMIT_OK);
    completed.store(true, std::memory_order_release);
  });
  other.join();
  EXPECT_TRUE(completed.load(std::memory_order_acquire));
  EXPECT_EQ(snapshot_of(stalled).state, NALLOC_METADATA_COMMITTING);
  EXPECT_EQ(snapshot_of(independent).state, NALLOC_METADATA_COMMITTED);
}

TEST(MetadataCommit, ReleasePublicationMakesInitializedMetadataVisible) {
  nalloc_metadata_commit_record *const record = reset_record(8U);
  std::uint64_t initialized_metadata = 0U;
  std::atomic<bool> owner_acquired{false};

  std::thread owner([&] {
    nalloc_metadata_commit_stamp stamp{};
    ASSERT_EQ(nalloc_metadata_commit_try_begin(
                  record, nalloc_owner_token_make(61U), &stamp),
              NALLOC_METADATA_COMMIT_ACQUIRED);
    owner_acquired.store(true, std::memory_order_release);
    initialized_metadata = UINT64_C(0xbadc0ffee0ddf00d);
    ASSERT_EQ(nalloc_metadata_commit_publish(record, stamp),
              NALLOC_METADATA_COMMIT_OK);
  });
  std::thread observer([&] {
    while (!owner_acquired.load(std::memory_order_acquire)) {
    }
    nalloc_metadata_commit_stamp ignored{};
    while (nalloc_metadata_commit_try_begin(
               record, nalloc_owner_token_make(62U), &ignored) !=
           NALLOC_METADATA_COMMIT_READY) {
    }
    EXPECT_EQ(initialized_metadata, UINT64_C(0xbadc0ffee0ddf00d));
  });
  owner.join();
  observer.join();
}

TEST(MetadataCommit, OneExternallyAuthorizedRecoveryOwnerWins) {
  constexpr std::size_t thread_count = 8U;
  nalloc_metadata_commit_record *const record = reset_record(9U);
  nalloc_metadata_commit_stamp stalled{};
  ASSERT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(71U), &stalled),
            NALLOC_METADATA_COMMIT_ACQUIRED);

  std::array<nalloc_metadata_commit_try_result, thread_count> results{};
  std::array<nalloc_metadata_commit_stamp, thread_count> stamps{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t index = 0U; index < thread_count; ++index) {
    threads[index] = std::thread([&, index] {
      results[index] = nalloc_metadata_commit_try_recover(
          record, stalled,
          nalloc_owner_token_make(static_cast<std::uint32_t>(80U + index)),
          &stamps[index]);
    });
  }
  for (auto &thread : threads) {
    thread.join();
  }

  std::size_t acquired = 0U;
  std::size_t skipped = 0U;
  for (const auto result : results) {
    acquired += result == NALLOC_METADATA_COMMIT_ACQUIRED ? 1U : 0U;
    skipped += result == NALLOC_METADATA_COMMIT_SKIP ? 1U : 0U;
  }
  EXPECT_EQ(acquired, 1U);
  EXPECT_EQ(skipped, thread_count - 1U);
  const nalloc_metadata_commit_snapshot recovered = snapshot_of(record);
  EXPECT_EQ(recovered.state, NALLOC_METADATA_COMMITTING);
  EXPECT_EQ(recovered.generation, stalled.generation + 1U);
  EXPECT_NE(recovered.owner.value, stalled.owner.value);
}

TEST(MetadataCommit, RejectsCorruptionStaleStampsAndGenerationWrap) {
  nalloc_metadata_commit_record *const record = reset_record(10U);
  nalloc_metadata_commit_stamp stamp{};
  ASSERT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(91U), &stamp),
            NALLOC_METADATA_COMMIT_ACQUIRED);
  EXPECT_EQ(nalloc_metadata_commit_publish(
                record, {stamp.owner, stamp.generation + 1U}),
            NALLOC_METADATA_COMMIT_STATE_MISMATCH);

  ASSERT_TRUE(nalloc_test_metadata_commit_force_raw(
      10U, metadata_raw(UINT8_C(7), 1U, 91U)));
  EXPECT_FALSE(nalloc_metadata_commit_is_canonical(record));
  EXPECT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(92U), &stamp),
            NALLOC_METADATA_COMMIT_TRY_INVALID);

  ASSERT_TRUE(nalloc_test_metadata_commit_force_raw(
      10U, metadata_raw(NALLOC_METADATA_COMMITTING,
                        NALLOC_METADATA_COMMIT_GENERATION_MAX, 93U)));
  nalloc_metadata_commit_stamp recovery{};
  EXPECT_EQ(
      nalloc_metadata_commit_try_recover(
          record,
          {nalloc_owner_token_make(93U), NALLOC_METADATA_COMMIT_GENERATION_MAX},
          nalloc_owner_token_make(94U), &recovery),
      NALLOC_METADATA_COMMIT_GENERATION_EXHAUSTED);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_QUARANTINED);

  ASSERT_TRUE(nalloc_test_metadata_commit_force_raw(
      10U, metadata_raw(NALLOC_METADATA_UNCOMMITTED,
                        NALLOC_METADATA_COMMIT_GENERATION_MAX, UINT32_MAX)));
  EXPECT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(92U), &stamp),
            NALLOC_METADATA_COMMIT_GENERATION_EXHAUSTED);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_QUARANTINED);
}

TEST(MetadataCommit, RejectsInvalidArgumentsWithoutChangingOutputs) {
  nalloc_metadata_commit_record *const record = reset_record(12U);
  nalloc_metadata_commit_stamp output{nalloc_owner_token_make(101U), 102U};
  EXPECT_EQ(nalloc_metadata_commit_try_begin(
                nullptr, nalloc_owner_token_make(1U), &output),
            NALLOC_METADATA_COMMIT_TRY_INVALID);
  EXPECT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_invalid(), &output),
            NALLOC_METADATA_COMMIT_TRY_INVALID);
  EXPECT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(1U), nullptr),
            NALLOC_METADATA_COMMIT_TRY_INVALID);
  EXPECT_EQ(output.owner.value, 101U);
  EXPECT_EQ(output.generation, 102U);

  EXPECT_EQ(nalloc_metadata_commit_publish(nullptr, output),
            NALLOC_METADATA_COMMIT_INVALID);
  EXPECT_EQ(nalloc_metadata_commit_abort_unstarted(record, {}),
            NALLOC_METADATA_COMMIT_INVALID);
  EXPECT_EQ(nalloc_metadata_commit_quarantine(record, output,
                                              NALLOC_METADATA_COMMITTED),
            NALLOC_METADATA_COMMIT_INVALID);
  EXPECT_EQ(
      nalloc_metadata_commit_try_recover(record, output, output.owner, &output),
      NALLOC_METADATA_COMMIT_TRY_INVALID);
  EXPECT_FALSE(nalloc_metadata_commit_snapshot_read(nullptr, nullptr));
  EXPECT_FALSE(nalloc_metadata_commit_snapshot_read(record, nullptr));
  EXPECT_TRUE(nalloc_metadata_commit_is_canonical(record));
  EXPECT_EQ(snapshot_of(record).raw, 0U);
}

} // namespace
