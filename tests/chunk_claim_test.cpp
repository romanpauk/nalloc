#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/chunk_claim.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t group_base(std::uint32_t group_index) {
  return group_index * NALLOC_CHUNK_CLAIM_CAPACITY;
}

TEST(ChunkClaim, HasOneCacheLinePointerFreeLayout) {
  constexpr std::uint32_t group_index = 0U;
  ASSERT_TRUE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(group_base(group_index)),
      NALLOC_CHUNK_CLAIM_CAPACITY));
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(group_index);
  ASSERT_NE(group, nullptr);
  EXPECT_EQ(nalloc_test_chunk_claim_group_size(),
            NALLOC_CHUNK_CLAIM_GROUP_BYTES);
  EXPECT_EQ(nalloc_test_chunk_claim_group_alignment(), NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(group) % NALLOC_CACHE_LINE_BYTES,
            0U);
  EXPECT_TRUE(nalloc_chunk_claim_group_atomics_are_lock_free(group));
  EXPECT_TRUE(nalloc_chunk_claim_group_is_canonical(group));
}

TEST(ChunkClaim, ClaimsEveryBoundarySizedGroupInCircularOrder) {
  constexpr std::array<std::uint16_t, 6> chunk_counts{1U,  63U,  64U,
                                                      65U, 255U, 256U};
  for (std::uint32_t index = 0U; index < chunk_counts.size(); ++index) {
    const std::uint16_t chunk_count = chunk_counts[index];
    const std::uint32_t group_index = index + 1U;
    const std::uint32_t first_chunk = group_base(group_index);
    ASSERT_TRUE(nalloc_test_chunk_claim_group_reset(
        group_index, nalloc_chunk_id_make(first_chunk), chunk_count));
    nalloc_chunk_claim_group *const group =
        nalloc_test_chunk_claim_group(group_index);

    nalloc_chunk_id claimed = nalloc_chunk_id_invalid();
    ASSERT_TRUE(nalloc_chunk_claim_group_try_claim(
        group, static_cast<std::uint16_t>(chunk_count - 1U), &claimed));
    EXPECT_EQ(claimed.value, first_chunk + chunk_count - 1U);
    for (std::uint16_t expected = 0U; expected + 1U < chunk_count; ++expected) {
      ASSERT_TRUE(nalloc_chunk_claim_group_try_claim(
          group, static_cast<std::uint16_t>(chunk_count - 1U), &claimed));
      EXPECT_EQ(claimed.value, first_chunk + expected);
    }
    claimed = nalloc_chunk_id_make(UINT32_C(123));
    EXPECT_FALSE(nalloc_chunk_claim_group_try_claim(group, 0U, &claimed));
    EXPECT_EQ(claimed.value, UINT32_C(123));

    nalloc_chunk_claim_snapshot snapshot{};
    ASSERT_TRUE(nalloc_chunk_claim_group_snapshot_read(group, &snapshot));
    EXPECT_EQ(snapshot.available_count, 0U);
    EXPECT_EQ(snapshot.chunk_count, chunk_count);
    EXPECT_TRUE(nalloc_chunk_claim_group_is_canonical(group));

    for (std::uint16_t local = 0U; local < chunk_count; ++local) {
      const nalloc_chunk_id chunk = nalloc_chunk_id_make(first_chunk + local);
      EXPECT_TRUE(nalloc_chunk_claim_group_release_checked(group, chunk));
      EXPECT_FALSE(nalloc_chunk_claim_group_release_checked(group, chunk));
    }
    ASSERT_TRUE(nalloc_chunk_claim_group_snapshot_read(group, &snapshot));
    EXPECT_EQ(snapshot.available_count, chunk_count);
    EXPECT_TRUE(nalloc_chunk_claim_group_is_canonical(group));
  }
}

TEST(ChunkClaim, MatchesDeterministicRandomCircularModel) {
  constexpr std::uint32_t group_index = 8U;
  constexpr std::uint16_t chunk_count = 197U;
  constexpr std::size_t operation_count = 50000U;
  const std::uint32_t first_chunk = group_base(group_index);
  ASSERT_TRUE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(first_chunk), chunk_count));
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(group_index);
  std::array<bool, chunk_count> available{};
  available.fill(true);
  std::uint32_t random_state = UINT32_C(0x9e3779b9);

  for (std::size_t operation = 0U; operation < operation_count; ++operation) {
    random_state ^= random_state << 13U;
    random_state ^= random_state >> 17U;
    random_state ^= random_state << 5U;
    const std::uint16_t candidate =
        static_cast<std::uint16_t>(random_state % chunk_count);

    if ((random_state & UINT32_C(3)) != 0U) {
      nalloc_chunk_id claimed = nalloc_chunk_id_invalid();
      const auto first =
          std::find(available.begin() + candidate, available.end(), true);
      const auto wrapped = first != available.end()
                               ? first
                               : std::find(available.begin(),
                                           available.begin() + candidate, true);
      const bool expected =
          first != available.end() || wrapped != available.begin() + candidate;
      EXPECT_EQ(nalloc_chunk_claim_group_try_claim(group, candidate, &claimed),
                expected);
      if (expected) {
        const auto local =
            static_cast<std::uint16_t>(wrapped - available.begin());
        EXPECT_EQ(claimed.value, first_chunk + local);
        available[local] = false;
      }
    } else {
      const bool expected = !available[candidate];
      EXPECT_EQ(nalloc_chunk_claim_group_release_checked(
                    group, nalloc_chunk_id_make(first_chunk + candidate)),
                expected);
      if (expected) {
        available[candidate] = true;
      }
    }

    nalloc_chunk_claim_snapshot snapshot{};
    ASSERT_TRUE(nalloc_chunk_claim_group_snapshot_read(group, &snapshot));
    EXPECT_EQ(snapshot.available_count,
              std::count(available.begin(), available.end(), true));
    ASSERT_TRUE(nalloc_chunk_claim_group_is_canonical(group));
  }
}

TEST(ChunkClaim, AuthoritativeLeavesSurviveStalledSummaryPublication) {
  constexpr std::uint32_t group_index = 9U;
  const std::uint32_t first_chunk = group_base(group_index);
  ASSERT_TRUE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(first_chunk), 1U));
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(group_index);
  nalloc_chunk_id claimed = nalloc_chunk_id_invalid();
  ASSERT_TRUE(nalloc_chunk_claim_group_try_claim(group, 0U, &claimed));
  ASSERT_EQ(claimed.value, first_chunk);

  ASSERT_TRUE(nalloc_test_chunk_claim_leaf_only_release(
      group_index, nalloc_chunk_id_make(first_chunk)));
  EXPECT_FALSE(nalloc_chunk_claim_group_is_canonical(group));
  claimed = nalloc_chunk_id_invalid();
  EXPECT_TRUE(nalloc_chunk_claim_group_try_claim(group, 0U, &claimed));
  EXPECT_EQ(claimed.value, first_chunk);
  EXPECT_TRUE(nalloc_chunk_claim_group_is_canonical(group));

  ASSERT_TRUE(nalloc_test_chunk_claim_summary_only_publish(group_index, 0U));
  EXPECT_FALSE(nalloc_chunk_claim_group_is_canonical(group));
  EXPECT_FALSE(nalloc_chunk_claim_group_try_claim(group, 0U, &claimed));
  EXPECT_TRUE(nalloc_chunk_claim_group_is_canonical(group));
}

TEST(ChunkClaim, ConcurrentClaimsAreUniqueAndCrossThreadReturnsAreComplete) {
  constexpr std::uint32_t group_index = 10U;
  constexpr std::size_t thread_count = 8U;
  const std::uint32_t first_chunk = group_base(group_index);
  ASSERT_TRUE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(first_chunk),
      NALLOC_CHUNK_CLAIM_CAPACITY));
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(group_index);
  std::array<std::atomic<std::uint32_t>, NALLOC_CHUNK_CLAIM_CAPACITY> hits{};
  std::array<std::thread, thread_count> claimers;

  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    claimers[thread] = std::thread([&, thread] {
      std::uint16_t hint = static_cast<std::uint16_t>(thread * 31U);
      for (;;) {
        nalloc_chunk_id claimed = nalloc_chunk_id_invalid();
        if (!nalloc_chunk_claim_group_try_claim(group, hint, &claimed)) {
          return;
        }
        const std::uint32_t local = claimed.value - first_chunk;
        hits[local].fetch_add(1U, std::memory_order_relaxed);
        hint = static_cast<std::uint16_t>((local + 1U) %
                                          NALLOC_CHUNK_CLAIM_CAPACITY);
      }
    });
  }
  for (std::thread &thread : claimers) {
    thread.join();
  }
  for (const auto &hit : hits) {
    EXPECT_EQ(hit.load(std::memory_order_relaxed), 1U);
  }

  std::array<std::thread, thread_count> releasers;
  std::atomic<bool> release_failed{false};
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    releasers[thread] = std::thread([&, thread] {
      for (std::uint32_t local = static_cast<std::uint32_t>(thread);
           local < NALLOC_CHUNK_CLAIM_CAPACITY; local += thread_count) {
        if (!nalloc_chunk_claim_group_release_checked(
                group, nalloc_chunk_id_make(first_chunk + local))) {
          release_failed.store(true, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread &thread : releasers) {
    thread.join();
  }
  EXPECT_FALSE(release_failed.load(std::memory_order_relaxed));
  nalloc_chunk_claim_snapshot snapshot{};
  ASSERT_TRUE(nalloc_chunk_claim_group_snapshot_read(group, &snapshot));
  EXPECT_EQ(snapshot.available_count, NALLOC_CHUNK_CLAIM_CAPACITY);
  EXPECT_TRUE(nalloc_chunk_claim_group_is_canonical(group));
}

TEST(ChunkClaim, ConcurrentClaimReleaseChurnLosesNoChunk) {
  constexpr std::uint32_t group_index = 12U;
  constexpr std::uint16_t chunk_count = 64U;
  constexpr std::size_t thread_count = 8U;
  constexpr std::size_t operations_per_thread = 20000U;
  const std::uint32_t first_chunk = group_base(group_index);
  ASSERT_TRUE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(first_chunk), chunk_count));
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(group_index);
  std::array<std::atomic<std::uint32_t>, chunk_count> occupants{};
  std::atomic<bool> failed{false};
  std::array<std::thread, thread_count> threads;

  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      std::uint16_t hint = static_cast<std::uint16_t>(thread * 7U);
      for (std::size_t operation = 0U; operation < operations_per_thread;
           ++operation) {
        nalloc_chunk_id claimed = nalloc_chunk_id_invalid();
        bool acquired = false;
        for (std::size_t attempt = 0U; attempt < 1024U && !acquired;
             ++attempt) {
          acquired = nalloc_chunk_claim_group_try_claim(group, hint, &claimed);
        }
        if (!acquired) {
          failed.store(true, std::memory_order_relaxed);
          return;
        }
        const std::uint32_t local = claimed.value - first_chunk;
        if (occupants[local].fetch_add(1U, std::memory_order_relaxed) != 0U) {
          failed.store(true, std::memory_order_relaxed);
        }
        if (occupants[local].fetch_sub(1U, std::memory_order_relaxed) != 1U ||
            !nalloc_chunk_claim_group_release_checked(group, claimed)) {
          failed.store(true, std::memory_order_relaxed);
          return;
        }
        hint = static_cast<std::uint16_t>((local + 1U) % chunk_count);
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  nalloc_chunk_claim_snapshot snapshot{};
  ASSERT_TRUE(nalloc_chunk_claim_group_snapshot_read(group, &snapshot));
  EXPECT_EQ(snapshot.available_count, chunk_count);
  EXPECT_TRUE(nalloc_chunk_claim_group_is_canonical(group));
}

TEST(ChunkClaim, RejectsInvalidGeometryAndOperations) {
  constexpr std::uint32_t group_index = 11U;
  const std::uint32_t first_chunk = group_base(group_index);
  EXPECT_FALSE(nalloc_chunk_claim_group_initialize(
      nullptr, nalloc_chunk_id_make(first_chunk), 1U));
  EXPECT_FALSE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(first_chunk), 0U));
  EXPECT_FALSE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(first_chunk),
      static_cast<std::uint16_t>(NALLOC_CHUNK_CLAIM_CAPACITY + 1U)));
  EXPECT_FALSE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(first_chunk + 1U), 1U));
  EXPECT_FALSE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(UINT32_MAX - UINT32_C(255)), 256U));
  EXPECT_TRUE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(UINT32_MAX - UINT32_C(255)), 255U));

  ASSERT_TRUE(nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(first_chunk), 65U));
  nalloc_chunk_claim_group *const group =
      nalloc_test_chunk_claim_group(group_index);
  nalloc_chunk_id output = nalloc_chunk_id_make(UINT32_C(123));
  EXPECT_FALSE(nalloc_chunk_claim_group_try_claim(nullptr, 0U, &output));
  EXPECT_FALSE(nalloc_chunk_claim_group_try_claim(group, 0U, nullptr));
  EXPECT_FALSE(nalloc_chunk_claim_group_try_claim(group, 65U, &output));
  EXPECT_EQ(output.value, UINT32_C(123));
  EXPECT_FALSE(nalloc_chunk_claim_group_release_checked(
      nullptr, nalloc_chunk_id_make(first_chunk)));
  EXPECT_FALSE(nalloc_chunk_claim_group_release_checked(
      group, nalloc_chunk_id_make(first_chunk - 1U)));
  EXPECT_FALSE(nalloc_chunk_claim_group_release_checked(
      group, nalloc_chunk_id_make(first_chunk + 65U)));
  EXPECT_FALSE(nalloc_chunk_claim_group_release_checked(
      group, nalloc_chunk_id_invalid()));
  EXPECT_FALSE(nalloc_chunk_claim_group_snapshot_read(nullptr, nullptr));
  EXPECT_FALSE(nalloc_chunk_claim_group_snapshot_read(group, nullptr));
  EXPECT_FALSE(nalloc_chunk_claim_group_is_canonical(nullptr));
  EXPECT_FALSE(nalloc_chunk_claim_group_atomics_are_lock_free(nullptr));
}

} // namespace
