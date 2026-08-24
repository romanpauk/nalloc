#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/chunk_claim_directory.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t group_count = 4U;
constexpr std::size_t chunk_count =
    static_cast<std::size_t>(group_count) * NALLOC_CHUNK_CLAIM_CAPACITY;

nalloc_chunk_claim_directory *reset_directory(std::uint32_t first_group = 0U) {
  for (std::uint32_t group = 0U; group < group_count; ++group) {
    EXPECT_TRUE(nalloc_test_chunk_claim_group_reset(
        group,
        nalloc_chunk_id_make((first_group + group) *
                             NALLOC_CHUNK_CLAIM_CAPACITY),
        NALLOC_CHUNK_CLAIM_CAPACITY));
  }
  EXPECT_TRUE(
      nalloc_test_chunk_claim_directory_reset(first_group, group_count));
  return nalloc_test_chunk_claim_directory();
}

TEST(ChunkClaimDirectory, HasFixedCeilingFootprintAndLockFreeAtomics) {
  ASSERT_TRUE(nalloc_test_chunk_claim_directory_reset(
      0U, NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY));
  nalloc_chunk_claim_directory *const directory =
      nalloc_test_chunk_claim_directory();
  EXPECT_EQ(nalloc_test_chunk_claim_directory_size(),
            NALLOC_CHUNK_CLAIM_DIRECTORY_BYTES);
  EXPECT_EQ(nalloc_test_chunk_claim_directory_alignment(),
            NALLOC_CACHE_LINE_BYTES);
  EXPECT_TRUE(nalloc_chunk_claim_directory_atomics_are_lock_free(directory));
  EXPECT_TRUE(nalloc_chunk_claim_directory_is_canonical(directory));
}

TEST(ChunkClaimDirectory, StartsAtHintAndReleasesWithNonzeroGroupBase) {
  constexpr std::uint32_t first_group = 9U;
  nalloc_chunk_claim_directory *const directory = reset_directory(first_group);
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  std::uint32_t group = UINT32_MAX;
  ASSERT_EQ(nalloc_chunk_claim_directory_try_claim(
                directory, nalloc_test_chunk_claim_groups(), group_count, 2U,
                17U, 1U, &chunk, &group),
            NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED);
  EXPECT_EQ(group, 2U);
  EXPECT_EQ(chunk.value,
            (first_group + 2U) * NALLOC_CHUNK_CLAIM_CAPACITY + 17U);
  EXPECT_TRUE(nalloc_chunk_claim_directory_release_checked(
      directory, nalloc_test_chunk_claim_groups(), group_count, chunk));
  EXPECT_TRUE(nalloc_chunk_claim_directory_is_canonical(directory));
}

TEST(ChunkClaimDirectory, FallsBackWhenParentSummaryIsStaleNegative) {
  nalloc_chunk_claim_directory *const directory = reset_directory();
  ASSERT_TRUE(nalloc_test_chunk_claim_directory_clear_word_summary(0U));
  EXPECT_FALSE(nalloc_chunk_claim_directory_is_canonical(directory));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  std::uint32_t group = UINT32_MAX;
  EXPECT_EQ(nalloc_chunk_claim_directory_try_claim(
                directory, nalloc_test_chunk_claim_groups(), group_count, 3U,
                31U, 1U, &chunk, &group),
            NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED);
  EXPECT_EQ(group, 3U);
  EXPECT_TRUE(nalloc_chunk_claim_directory_release_checked(
      directory, nalloc_test_chunk_claim_groups(), group_count, chunk));
  EXPECT_TRUE(nalloc_chunk_claim_directory_is_canonical(directory));
}

TEST(ChunkClaimDirectory, ExhaustionAndRecoveryAreExact) {
  nalloc_chunk_claim_directory *const directory = reset_directory();
  std::array<nalloc_chunk_id, chunk_count> chunks{};
  for (std::uint32_t index = 0U; index < chunks.size(); ++index) {
    std::uint32_t group = 0U;
    ASSERT_EQ(nalloc_chunk_claim_directory_try_claim(
                  directory, nalloc_test_chunk_claim_groups(), group_count,
                  index % group_count, static_cast<std::uint16_t>(index % 256U),
                  group_count, &chunks[index], &group),
              NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED);
  }
  nalloc_chunk_id extra = nalloc_chunk_id_invalid();
  std::uint32_t group = 0U;
  EXPECT_EQ(nalloc_chunk_claim_directory_try_claim(
                directory, nalloc_test_chunk_claim_groups(), group_count, 0U,
                0U, group_count, &extra, &group),
            NALLOC_CHUNK_CLAIM_DIRECTORY_UNAVAILABLE);
  for (const nalloc_chunk_id chunk : chunks) {
    ASSERT_TRUE(nalloc_chunk_claim_directory_release_checked(
        directory, nalloc_test_chunk_claim_groups(), group_count, chunk));
  }
  EXPECT_TRUE(nalloc_chunk_claim_directory_is_canonical(directory));
}

TEST(ChunkClaimDirectory, SharedSelectionDoesNotDuplicateClaims) {
  nalloc_chunk_claim_directory *const directory = reset_directory();
  constexpr std::size_t thread_count = 8U;
  constexpr std::size_t claims_per_thread = 64U;
  std::array<std::atomic_uint8_t, chunk_count> observed{};
  std::atomic_bool failed{false};
  std::vector<std::thread> threads;
  threads.reserve(thread_count);
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads.emplace_back([&, thread] {
      std::array<nalloc_chunk_id, claims_per_thread> held{};
      for (std::size_t index = 0U; index < held.size(); ++index) {
        std::uint32_t group = 0U;
        if (nalloc_chunk_claim_directory_try_claim(
                directory, nalloc_test_chunk_claim_groups(), group_count,
                static_cast<std::uint32_t>(thread % group_count),
                static_cast<std::uint16_t>((thread * 29U + index) % 256U),
                group_count, &held[index],
                &group) != NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED ||
            observed[held[index].value].fetch_add(1U) != 0U) {
          failed.store(true);
          return;
        }
      }
      for (const nalloc_chunk_id chunk : held) {
        if (!nalloc_chunk_claim_directory_release_checked(
                directory, nalloc_test_chunk_claim_groups(), group_count,
                chunk)) {
          failed.store(true);
        }
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  EXPECT_FALSE(failed.load());
  EXPECT_TRUE(nalloc_chunk_claim_directory_is_canonical(directory));
}

TEST(ChunkClaimDirectory, RejectsInvalidDimensionsAndOutputs) {
  nalloc_chunk_claim_directory *const directory = reset_directory();
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  std::uint32_t group = 0U;
  EXPECT_EQ(nalloc_chunk_claim_directory_try_claim(
                directory, nalloc_test_chunk_claim_groups(), group_count, 0U,
                0U, 0U, &chunk, &group),
            NALLOC_CHUNK_CLAIM_DIRECTORY_INVALID);
  EXPECT_EQ(nalloc_chunk_claim_directory_try_claim(
                directory, nalloc_test_chunk_claim_groups(), group_count, 0U,
                256U, 1U, &chunk, &group),
            NALLOC_CHUNK_CLAIM_DIRECTORY_INVALID);
  EXPECT_FALSE(nalloc_chunk_claim_directory_release_checked(
      directory, nalloc_test_chunk_claim_groups(), group_count,
      nalloc_chunk_id_invalid()));
}

} // namespace
