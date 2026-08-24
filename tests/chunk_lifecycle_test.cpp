#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/chunk_claim.h"
#include "nalloc/internal/chunk_lifecycle.h"
#include "test-support/chunk_claim_groups.h"
#include "test-support/chunk_lifecycle_records.h"

namespace {

constexpr std::uint64_t lifecycle_raw(std::uint8_t state,
                                      std::uint32_t generation,
                                      std::uint32_t owner) {
  return state | (static_cast<std::uint64_t>(generation) << 3U) |
         (static_cast<std::uint64_t>(owner) << 32U);
}

nalloc_chunk_lifecycle_record *reset_record(std::uint32_t index) {
  EXPECT_TRUE(nalloc_test_chunk_lifecycle_record_reset(index));
  return nalloc_test_chunk_lifecycle_record(index);
}

nalloc_chunk_lifecycle_snapshot
snapshot_of(nalloc_chunk_lifecycle_record *record) {
  nalloc_chunk_lifecycle_snapshot snapshot{};
  EXPECT_TRUE(nalloc_chunk_lifecycle_snapshot_read(record, &snapshot));
  return snapshot;
}

std::uint32_t model_owner(std::uint32_t candidate,
                          std::uint32_t excluded = UINT32_MAX) {
  if (candidate == UINT32_MAX || candidate == excluded) {
    candidate ^= UINT32_C(0x80000000);
  }
  if (candidate == UINT32_MAX || candidate == excluded) {
    candidate = excluded == 1U ? 2U : 1U;
  }
  return candidate;
}

TEST(ChunkLifecycle, UsesOneDenseLockFreeWordWithCanonicalZeroState) {
  nalloc_chunk_lifecycle_record *const record = reset_record(0U);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(nalloc_test_chunk_lifecycle_record_size(),
            NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES);
  EXPECT_EQ(nalloc_test_chunk_lifecycle_record_alignment(),
            sizeof(std::uint64_t));
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(record) % sizeof(std::uint64_t),
            0U);
  EXPECT_TRUE(nalloc_chunk_lifecycle_atomic_is_lock_free(record));
  EXPECT_TRUE(nalloc_chunk_lifecycle_is_canonical(record));

  const nalloc_chunk_lifecycle_snapshot snapshot = snapshot_of(record);
  EXPECT_EQ(snapshot.raw, 0U);
  EXPECT_EQ(snapshot.state, NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED);
  EXPECT_EQ(snapshot.generation, 0U);
  EXPECT_FALSE(nalloc_owner_token_is_valid(snapshot.owner));
}

TEST(ChunkLifecycle, InitializesDenseCommittedRecordArraysCanonically) {
  nalloc_chunk_lifecycle_record *const records =
      nalloc_test_chunk_lifecycle_record(240U);
  ASSERT_NE(records, nullptr);
  ASSERT_TRUE(nalloc_chunk_lifecycle_array_initialize(records, 8U));
  for (std::uint32_t index = 240U; index < 248U; ++index) {
    nalloc_chunk_lifecycle_record *const record =
        nalloc_test_chunk_lifecycle_record(index);
    ASSERT_NE(record, nullptr);
    EXPECT_TRUE(nalloc_chunk_lifecycle_is_canonical(record));
    EXPECT_EQ(snapshot_of(record).raw, 0U);
  }
  EXPECT_FALSE(nalloc_chunk_lifecycle_array_initialize(nullptr, 8U));
  EXPECT_FALSE(nalloc_chunk_lifecycle_array_initialize(records, 0U));
}

TEST(ChunkLifecycle, PublishesOwnsRetiresAndRollsBackWithoutReusingGeneration) {
  nalloc_chunk_lifecycle_record *const record = reset_record(1U);
  nalloc_chunk_owner_stamp first{};
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                record, nalloc_owner_token_make(11U), &first),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(first.owner.value, 11U);
  EXPECT_EQ(first.generation, 1U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_CHUNK_LIFECYCLE_INITIALIZING);
  EXPECT_EQ(nalloc_chunk_lifecycle_publish_initialized(record, first),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_CHUNK_LIFECYCLE_OWNED);

  const nalloc_chunk_owner_stamp stale{nalloc_owner_token_make(12U),
                                       first.generation};
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_retire(record, stale),
            NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH);
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_retire(record, first),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_CHUNK_LIFECYCLE_RETIRING);
  EXPECT_EQ(nalloc_chunk_lifecycle_finish_retire(record, first),
            NALLOC_CHUNK_LIFECYCLE_OK);

  const nalloc_chunk_lifecycle_snapshot available = snapshot_of(record);
  EXPECT_EQ(available.state, NALLOC_CHUNK_LIFECYCLE_AVAILABLE);
  EXPECT_EQ(available.generation, 1U);
  EXPECT_FALSE(nalloc_owner_token_is_valid(available.owner));
  EXPECT_EQ(nalloc_chunk_lifecycle_finish_retire(record, first),
            NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH);

  nalloc_chunk_owner_stamp second{};
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                record, nalloc_owner_token_make(12U), &second),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(second.generation, 2U);
  EXPECT_EQ(nalloc_chunk_lifecycle_abort_initialization(record, second),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_CHUNK_LIFECYCLE_AVAILABLE);
  EXPECT_EQ(snapshot_of(record).generation, 2U);
}

TEST(ChunkLifecycle, AdoptsOnlyPublishedAbandonmentAndPreservesAbaDefense) {
  nalloc_chunk_lifecycle_record *const record = reset_record(2U);
  nalloc_chunk_owner_stamp original{};
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                record, nalloc_owner_token_make(21U), &original),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_publish_initialized(record, original),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_publish_abandoned(record, original),
            NALLOC_CHUNK_LIFECYCLE_OK);

  nalloc_chunk_owner_stamp adopting{};
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_adoption(
                record, original, nalloc_owner_token_make(22U), &adopting),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(adopting.owner.value, 22U);
  EXPECT_EQ(adopting.generation, 2U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_CHUNK_LIFECYCLE_ADOPTING);

  nalloc_chunk_owner_stamp restored{};
  EXPECT_EQ(nalloc_chunk_lifecycle_restore_abandoned(record, adopting,
                                                     original.owner, &restored),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(restored.owner.value, original.owner.value);
  EXPECT_EQ(restored.generation, 2U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_CHUNK_LIFECYCLE_ABANDONED);
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_adoption(
                record, original, nalloc_owner_token_make(23U), &adopting),
            NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH);

  ASSERT_EQ(nalloc_chunk_lifecycle_begin_adoption(
                record, restored, nalloc_owner_token_make(23U), &adopting),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(adopting.generation, 3U);
  EXPECT_EQ(nalloc_chunk_lifecycle_publish_adopted(record, adopting),
            NALLOC_CHUNK_LIFECYCLE_OK);
  const nalloc_chunk_lifecycle_snapshot owned = snapshot_of(record);
  EXPECT_EQ(owned.state, NALLOC_CHUNK_LIFECYCLE_OWNED);
  EXPECT_EQ(owned.owner.value, 23U);
  EXPECT_EQ(owned.generation, 3U);
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_retire(record, original),
            NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH);
}

TEST(ChunkLifecycle, MatchesDeterministicIndependentTransitionModel) {
  constexpr std::size_t operation_count = 50000U;
  nalloc_chunk_lifecycle_record *const record = reset_record(3U);
  nalloc_chunk_lifecycle_state state = NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED;
  nalloc_chunk_owner_stamp stamp{};
  nalloc_owner_token recovery_owner = nalloc_owner_token_invalid();
  std::uint32_t random = UINT32_C(0x6d2b79f5);

  for (std::size_t operation = 0U; operation < operation_count; ++operation) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    switch (state) {
    case NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED:
    case NALLOC_CHUNK_LIFECYCLE_AVAILABLE: {
      nalloc_chunk_owner_stamp next{};
      ASSERT_EQ(
          nalloc_chunk_lifecycle_begin_claimed(
              record, nalloc_owner_token_make(model_owner(random)), &next),
          NALLOC_CHUNK_LIFECYCLE_OK);
      stamp = next;
      state = NALLOC_CHUNK_LIFECYCLE_INITIALIZING;
      break;
    }
    case NALLOC_CHUNK_LIFECYCLE_INITIALIZING:
      if ((random & 3U) == 0U) {
        ASSERT_EQ(nalloc_chunk_lifecycle_abort_initialization(record, stamp),
                  NALLOC_CHUNK_LIFECYCLE_OK);
        state = NALLOC_CHUNK_LIFECYCLE_AVAILABLE;
      } else {
        ASSERT_EQ(nalloc_chunk_lifecycle_publish_initialized(record, stamp),
                  NALLOC_CHUNK_LIFECYCLE_OK);
        state = NALLOC_CHUNK_LIFECYCLE_OWNED;
      }
      break;
    case NALLOC_CHUNK_LIFECYCLE_OWNED:
      if ((random & 3U) == 0U) {
        ASSERT_EQ(nalloc_chunk_lifecycle_publish_abandoned(record, stamp),
                  NALLOC_CHUNK_LIFECYCLE_OK);
        state = NALLOC_CHUNK_LIFECYCLE_ABANDONED;
      } else {
        ASSERT_EQ(nalloc_chunk_lifecycle_begin_retire(record, stamp),
                  NALLOC_CHUNK_LIFECYCLE_OK);
        state = NALLOC_CHUNK_LIFECYCLE_RETIRING;
      }
      break;
    case NALLOC_CHUNK_LIFECYCLE_RETIRING:
      ASSERT_EQ(nalloc_chunk_lifecycle_finish_retire(record, stamp),
                NALLOC_CHUNK_LIFECYCLE_OK);
      state = NALLOC_CHUNK_LIFECYCLE_AVAILABLE;
      break;
    case NALLOC_CHUNK_LIFECYCLE_ABANDONED: {
      recovery_owner = stamp.owner;
      nalloc_chunk_owner_stamp next{};
      const std::uint32_t owner = model_owner(random, recovery_owner.value);
      ASSERT_EQ(nalloc_chunk_lifecycle_begin_adoption(
                    record, stamp, nalloc_owner_token_make(owner), &next),
                NALLOC_CHUNK_LIFECYCLE_OK);
      stamp = next;
      state = NALLOC_CHUNK_LIFECYCLE_ADOPTING;
      break;
    }
    case NALLOC_CHUNK_LIFECYCLE_ADOPTING:
      if ((random & 3U) == 0U) {
        nalloc_chunk_owner_stamp restored{};
        ASSERT_EQ(nalloc_chunk_lifecycle_restore_abandoned(
                      record, stamp, recovery_owner, &restored),
                  NALLOC_CHUNK_LIFECYCLE_OK);
        stamp = restored;
        state = NALLOC_CHUNK_LIFECYCLE_ABANDONED;
      } else {
        ASSERT_EQ(nalloc_chunk_lifecycle_publish_adopted(record, stamp),
                  NALLOC_CHUNK_LIFECYCLE_OK);
        state = NALLOC_CHUNK_LIFECYCLE_OWNED;
      }
      break;
    default:
      FAIL() << "unexpected model state";
    }

    const nalloc_chunk_lifecycle_snapshot snapshot = snapshot_of(record);
    ASSERT_EQ(snapshot.state, state);
    if (state == NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED) {
      EXPECT_EQ(snapshot.generation, 0U);
    } else {
      EXPECT_EQ(snapshot.generation, stamp.generation);
    }
    if (state == NALLOC_CHUNK_LIFECYCLE_AVAILABLE) {
      EXPECT_FALSE(nalloc_owner_token_is_valid(snapshot.owner));
    } else if (state != NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED) {
      EXPECT_EQ(snapshot.owner.value, stamp.owner.value);
    }
    ASSERT_TRUE(nalloc_chunk_lifecycle_is_canonical(record));
  }
}

TEST(ChunkLifecycle, OneAdopterWinsWithoutWaitingForTheWinner) {
  constexpr std::size_t thread_count = 8U;
  nalloc_chunk_lifecycle_record *const record = reset_record(4U);
  nalloc_chunk_owner_stamp abandoned{};
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                record, nalloc_owner_token_make(31U), &abandoned),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_publish_initialized(record, abandoned),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_publish_abandoned(record, abandoned),
            NALLOC_CHUNK_LIFECYCLE_OK);

  std::array<nalloc_chunk_lifecycle_result, thread_count> results{};
  std::array<nalloc_chunk_owner_stamp, thread_count> stamps{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      results[thread] = nalloc_chunk_lifecycle_begin_adoption(
          record, abandoned,
          nalloc_owner_token_make(static_cast<std::uint32_t>(40U + thread)),
          &stamps[thread]);
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }

  std::size_t winner = thread_count;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    if (results[thread] == NALLOC_CHUNK_LIFECYCLE_OK) {
      ASSERT_EQ(winner, thread_count);
      winner = thread;
    } else {
      EXPECT_EQ(results[thread], NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH);
    }
  }
  ASSERT_LT(winner, thread_count);
  EXPECT_EQ(nalloc_chunk_lifecycle_publish_adopted(record, stamps[winner]),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(snapshot_of(record).owner.value, 40U + winner);
}

TEST(ChunkLifecycle, StalledInitializerDoesNotBlockAnotherChunk) {
  constexpr std::uint32_t claim_group_index = 20U;
  constexpr std::uint32_t first_chunk =
      claim_group_index * NALLOC_CHUNK_CLAIM_CAPACITY;
  ASSERT_TRUE(nalloc_test_chunk_claim_group_reset(
      claim_group_index, nalloc_chunk_id_make(first_chunk), 2U));
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(claim_group_index);
  nalloc_chunk_lifecycle_record *const first_record = reset_record(20U);
  nalloc_chunk_lifecycle_record *const second_record = reset_record(21U);
  std::atomic<bool> initializing{false};
  std::atomic<bool> resume{false};
  std::atomic<bool> worker_failed{false};
  nalloc_chunk_owner_stamp first_stamp{};

  std::thread stalled([&] {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    if (!nalloc_chunk_claim_group_try_claim(group, 0U, &chunk) ||
        chunk.value != first_chunk ||
        nalloc_chunk_lifecycle_begin_claimed(
            first_record, nalloc_owner_token_make(51U), &first_stamp) !=
            NALLOC_CHUNK_LIFECYCLE_OK) {
      worker_failed.store(true, std::memory_order_relaxed);
      initializing.store(true, std::memory_order_release);
      return;
    }
    initializing.store(true, std::memory_order_release);
    while (!resume.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    if (nalloc_chunk_lifecycle_abort_initialization(
            first_record, first_stamp) != NALLOC_CHUNK_LIFECYCLE_OK ||
        !nalloc_chunk_claim_group_release_checked(group, chunk)) {
      worker_failed.store(true, std::memory_order_relaxed);
    }
  });

  while (!initializing.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  if (worker_failed.load(std::memory_order_relaxed)) {
    stalled.join();
    FAIL() << "initializer setup failed";
  }
  nalloc_chunk_id second_chunk = nalloc_chunk_id_invalid();
  if (!nalloc_chunk_claim_group_try_claim(group, 0U, &second_chunk) ||
      second_chunk.value != first_chunk + 1U) {
    resume.store(true, std::memory_order_release);
    stalled.join();
    FAIL() << "unrelated claim did not progress";
  }
  nalloc_chunk_owner_stamp second_stamp{};
  if (nalloc_chunk_lifecycle_begin_claimed(
          second_record, nalloc_owner_token_make(52U), &second_stamp) !=
          NALLOC_CHUNK_LIFECYCLE_OK ||
      nalloc_chunk_lifecycle_publish_initialized(second_record, second_stamp) !=
          NALLOC_CHUNK_LIFECYCLE_OK) {
    resume.store(true, std::memory_order_release);
    stalled.join();
    FAIL() << "unrelated lifecycle publication failed";
  }
  EXPECT_EQ(snapshot_of(first_record).state,
            NALLOC_CHUNK_LIFECYCLE_INITIALIZING);
  EXPECT_EQ(snapshot_of(second_record).state, NALLOC_CHUNK_LIFECYCLE_OWNED);

  resume.store(true, std::memory_order_release);
  stalled.join();
  EXPECT_FALSE(worker_failed.load(std::memory_order_relaxed));
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_retire(second_record, second_stamp),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_finish_retire(second_record, second_stamp),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_TRUE(nalloc_chunk_claim_group_release_checked(group, second_chunk));
}

TEST(ChunkLifecycle, GenerationExhaustionQuarantinesInsteadOfWrapping) {
  constexpr std::uint32_t available_index = 5U;
  nalloc_chunk_lifecycle_record *const available =
      reset_record(available_index);
  ASSERT_TRUE(nalloc_test_chunk_lifecycle_force_raw(
      available_index,
      lifecycle_raw(NALLOC_CHUNK_LIFECYCLE_AVAILABLE,
                    NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX - 1U, UINT32_MAX)));
  nalloc_chunk_owner_stamp final{};
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                available, nalloc_owner_token_make(61U), &final),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(final.generation, NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX);
  ASSERT_EQ(nalloc_chunk_lifecycle_publish_initialized(available, final),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_retire(available, final),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_finish_retire(available, final),
            NALLOC_CHUNK_LIFECYCLE_OK);

  nalloc_chunk_owner_stamp unchanged{nalloc_owner_token_make(777U), 888U};
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                available, nalloc_owner_token_make(62U), &unchanged),
            NALLOC_CHUNK_LIFECYCLE_GENERATION_EXHAUSTED);
  EXPECT_EQ(unchanged.owner.value, 777U);
  EXPECT_EQ(unchanged.generation, 888U);
  const nalloc_chunk_lifecycle_snapshot exhausted = snapshot_of(available);
  EXPECT_EQ(exhausted.state, NALLOC_CHUNK_LIFECYCLE_QUARANTINED);
  EXPECT_EQ(exhausted.generation, NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX);
  EXPECT_FALSE(nalloc_owner_token_is_valid(exhausted.owner));

  constexpr std::uint32_t abandoned_index = 6U;
  nalloc_chunk_lifecycle_record *const abandoned =
      reset_record(abandoned_index);
  ASSERT_TRUE(nalloc_test_chunk_lifecycle_force_raw(
      abandoned_index,
      lifecycle_raw(NALLOC_CHUNK_LIFECYCLE_ABANDONED,
                    NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX, 63U)));
  EXPECT_EQ(
      nalloc_chunk_lifecycle_begin_adoption(
          abandoned,
          {nalloc_owner_token_make(63U), NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX},
          nalloc_owner_token_make(64U), &unchanged),
      NALLOC_CHUNK_LIFECYCLE_GENERATION_EXHAUSTED);
  const nalloc_chunk_lifecycle_snapshot adoption_exhausted =
      snapshot_of(abandoned);
  EXPECT_EQ(adoption_exhausted.state, NALLOC_CHUNK_LIFECYCLE_QUARANTINED);
  EXPECT_EQ(adoption_exhausted.owner.value, 63U);
}

TEST(ChunkLifecycle, QuarantinesOnlyTheExactUncertainTransition) {
  nalloc_chunk_lifecycle_record *const initializing = reset_record(8U);
  nalloc_chunk_owner_stamp initializing_stamp{};
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_claimed(initializing,
                                                 nalloc_owner_token_make(81U),
                                                 &initializing_stamp),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(
      nalloc_chunk_lifecycle_quarantine(initializing, initializing_stamp,
                                        NALLOC_CHUNK_LIFECYCLE_INITIALIZING),
      NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(snapshot_of(initializing).state,
            NALLOC_CHUNK_LIFECYCLE_QUARANTINED);
  EXPECT_EQ(nalloc_chunk_lifecycle_publish_initialized(initializing,
                                                       initializing_stamp),
            NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH);

  nalloc_chunk_lifecycle_record *const retiring = reset_record(9U);
  nalloc_chunk_owner_stamp retiring_stamp{};
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                retiring, nalloc_owner_token_make(82U), &retiring_stamp),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(
      nalloc_chunk_lifecycle_publish_initialized(retiring, retiring_stamp),
      NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_retire(retiring, retiring_stamp),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(nalloc_chunk_lifecycle_quarantine(retiring, retiring_stamp,
                                              NALLOC_CHUNK_LIFECYCLE_RETIRING),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(snapshot_of(retiring).state, NALLOC_CHUNK_LIFECYCLE_QUARANTINED);

  nalloc_chunk_lifecycle_record *const adopting = reset_record(10U);
  nalloc_chunk_owner_stamp abandoned_stamp{};
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                adopting, nalloc_owner_token_make(83U), &abandoned_stamp),
            NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(
      nalloc_chunk_lifecycle_publish_initialized(adopting, abandoned_stamp),
      NALLOC_CHUNK_LIFECYCLE_OK);
  ASSERT_EQ(nalloc_chunk_lifecycle_publish_abandoned(adopting, abandoned_stamp),
            NALLOC_CHUNK_LIFECYCLE_OK);
  nalloc_chunk_owner_stamp adopting_stamp{};
  ASSERT_EQ(nalloc_chunk_lifecycle_begin_adoption(adopting, abandoned_stamp,
                                                  nalloc_owner_token_make(84U),
                                                  &adopting_stamp),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(nalloc_chunk_lifecycle_quarantine(adopting, adopting_stamp,
                                              NALLOC_CHUNK_LIFECYCLE_ADOPTING),
            NALLOC_CHUNK_LIFECYCLE_OK);
  EXPECT_EQ(snapshot_of(adopting).state, NALLOC_CHUNK_LIFECYCLE_QUARANTINED);
}

TEST(ChunkLifecycle, RejectsInvalidAndNoncanonicalStateWithoutChangingOutput) {
  constexpr std::uint32_t record_index = 7U;
  nalloc_chunk_lifecycle_record *const record = reset_record(record_index);
  nalloc_chunk_owner_stamp output{nalloc_owner_token_make(71U), 72U};
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                nullptr, nalloc_owner_token_make(1U), &output),
            NALLOC_CHUNK_LIFECYCLE_INVALID);
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                record, nalloc_owner_token_invalid(), &output),
            NALLOC_CHUNK_LIFECYCLE_INVALID);
  EXPECT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                record, nalloc_owner_token_make(1U), nullptr),
            NALLOC_CHUNK_LIFECYCLE_INVALID);
  EXPECT_EQ(output.owner.value, 71U);
  EXPECT_EQ(output.generation, 72U);
  EXPECT_FALSE(nalloc_chunk_lifecycle_initialize(nullptr));
  EXPECT_FALSE(nalloc_chunk_lifecycle_atomic_is_lock_free(nullptr));
  EXPECT_FALSE(nalloc_chunk_lifecycle_snapshot_read(nullptr, nullptr));
  EXPECT_FALSE(nalloc_chunk_lifecycle_snapshot_read(record, nullptr));
  EXPECT_FALSE(nalloc_chunk_lifecycle_is_canonical(nullptr));

  const nalloc_chunk_owner_stamp invalid_stamp{nalloc_owner_token_invalid(),
                                               0U};
  EXPECT_EQ(nalloc_chunk_lifecycle_publish_initialized(record, invalid_stamp),
            NALLOC_CHUNK_LIFECYCLE_INVALID);
  EXPECT_EQ(nalloc_chunk_lifecycle_quarantine(record, invalid_stamp,
                                              NALLOC_CHUNK_LIFECYCLE_OWNED),
            NALLOC_CHUNK_LIFECYCLE_INVALID);

  constexpr std::array<std::uint64_t, 5> corrupt{
      lifecycle_raw(NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED, 1U, 0U),
      lifecycle_raw(NALLOC_CHUNK_LIFECYCLE_INITIALIZING, 0U, 1U),
      lifecycle_raw(NALLOC_CHUNK_LIFECYCLE_OWNED, 1U, UINT32_MAX),
      lifecycle_raw(NALLOC_CHUNK_LIFECYCLE_AVAILABLE, 1U, 1U),
      lifecycle_raw(NALLOC_CHUNK_LIFECYCLE_QUARANTINED, 0U, 1U),
  };
  for (const std::uint64_t raw : corrupt) {
    ASSERT_TRUE(nalloc_test_chunk_lifecycle_force_raw(record_index, raw));
    EXPECT_FALSE(nalloc_chunk_lifecycle_is_canonical(record));
    EXPECT_EQ(nalloc_chunk_lifecycle_begin_claimed(
                  record, nalloc_owner_token_make(2U), &output),
              NALLOC_CHUNK_LIFECYCLE_INVALID);
    EXPECT_EQ(output.owner.value, 71U);
    EXPECT_EQ(output.generation, 72U);
  }
}

} // namespace
