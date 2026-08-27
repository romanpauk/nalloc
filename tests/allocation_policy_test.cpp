#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "nalloc/internal/allocation_policy.h"

namespace {

constexpr std::array<std::size_t, 13> alignments{
    1U, 2U, 4U, 8U, 16U, 32U, 64U, 128U, 256U, 512U, 1024U, 2048U, 4096U,
};
constexpr std::size_t medium_256k = std::size_t{256U} * 1024U;
constexpr std::size_t medium_1m = std::size_t{1024U} * 1024U;

TEST(AllocationPolicy, FreezesCompactGeneratedCandidates) {
  EXPECT_EQ(sizeof(nalloc_allocation_policy_record), 2U);
  EXPECT_EQ(sizeof(nalloc_allocation_policy_records), 4U);
  EXPECT_EQ(sizeof(nalloc_allocation_route), 8U);

  const auto *short_medium =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_256K);
  const auto *long_medium =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  EXPECT_TRUE(nalloc_allocation_policy_record_is_canonical(short_medium));
  EXPECT_TRUE(nalloc_allocation_policy_record_is_canonical(long_medium));
  EXPECT_EQ(short_medium->medium_max_pages, 64U);
  EXPECT_EQ(long_medium->medium_max_pages, 256U);
  EXPECT_EQ(nalloc_allocation_policy_medium_limit(short_medium), medium_256k);
  EXPECT_EQ(nalloc_allocation_policy_medium_limit(long_medium), medium_1m);
  EXPECT_EQ(NALLOC_ALLOCATION_POLICY_DEFAULT_MEDIUM_MAX_BYTES, medium_1m);
  EXPECT_EQ(NALLOC_ALLOCATION_POLICY_DEFAULT,
            NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  EXPECT_EQ(nalloc_allocation_policy_default(), long_medium);
}

TEST(AllocationPolicy, SelectsAlignedSmallClassesExhaustively) {
  const auto *policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  for (const std::size_t alignment : alignments) {
    for (std::size_t size = 1U; size <= NALLOC_SIZE_CLASS_SMALL_LIMIT; ++size) {
      const nalloc_allocation_route route =
          nalloc_allocation_policy_route_unchecked(policy, size, alignment);
      const std::size_t effective_alignment =
          alignment < NALLOC_ALLOCATION_POLICY_SMALL_ALIGNMENT
              ? NALLOC_ALLOCATION_POLICY_SMALL_ALIGNMENT
              : alignment;
      const std::size_t aligned_size =
          (size + effective_alignment - 1U) & ~(effective_alignment - 1U);
      if (aligned_size <= NALLOC_SIZE_CLASS_SMALL_LIMIT) {
        ASSERT_EQ(route.regime, NALLOC_ALLOCATION_SMALL);
        ASSERT_TRUE(nalloc_class_id_is_valid(route.size_class));
        const auto *record = nalloc_size_class_record_for(route.size_class);
        const std::size_t class_size = nalloc_size_class_size(record);
        EXPECT_GE(class_size, size);
        EXPECT_EQ(class_size % effective_alignment, 0U);
        EXPECT_EQ(route.page_count, 0U);
      } else {
        EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
      }
    }
  }
}

TEST(AllocationPolicy, RoutesEveryRegimeAndCandidateBoundary) {
  const auto *short_medium =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_256K);
  const auto *long_medium =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);

  auto route = nalloc_allocation_policy_route_unchecked(
      short_medium, NALLOC_SIZE_CLASS_SMALL_LIMIT, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_SMALL);
  EXPECT_EQ(route.size_class.value, NALLOC_SIZE_CLASS_COUNT - 1U);

  route = nalloc_allocation_policy_route_unchecked(
      short_medium, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
  EXPECT_EQ(route.page_count, 9U);
  EXPECT_FALSE(nalloc_class_id_is_valid(route.size_class));

  route = nalloc_allocation_policy_route_unchecked(short_medium, medium_256k,
                                                   4096U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
  EXPECT_EQ(route.page_count, 64U);

  route = nalloc_allocation_policy_route_unchecked(short_medium,
                                                   medium_256k + 1U, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_LARGE);
  EXPECT_EQ(route.page_count, 65U);
  EXPECT_FALSE(nalloc_class_id_is_valid(route.size_class));
  route = nalloc_allocation_policy_route_unchecked(long_medium,
                                                   medium_256k + 1U, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
  EXPECT_EQ(route.page_count, 65U);

  route = nalloc_allocation_policy_route_unchecked(long_medium, medium_1m, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
  EXPECT_EQ(route.page_count, 256U);
  route = nalloc_allocation_policy_route_unchecked(long_medium, medium_1m + 1U,
                                                   16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_LARGE);
  EXPECT_EQ(route.page_count, 257U);
  EXPECT_FALSE(nalloc_class_id_is_valid(route.size_class));

  route = nalloc_allocation_policy_route_unchecked(long_medium, 16U, 8192U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_LARGE);
  EXPECT_EQ(route.page_count, 1U);
}

TEST(AllocationPolicy, CheckedBoundaryRejectsInvalidInputsAndRecords) {
  const auto *policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  EXPECT_EQ(nalloc_allocation_policy_record_checked(0U),
            &nalloc_allocation_policy_records[0]);
  EXPECT_EQ(
      nalloc_allocation_policy_record_checked(NALLOC_ALLOCATION_POLICY_COUNT),
      nullptr);
  EXPECT_FALSE(nalloc_allocation_policy_record_is_canonical(nullptr));

  nalloc_allocation_policy_record corrupt{0U};
  EXPECT_FALSE(nalloc_allocation_policy_record_is_canonical(&corrupt));
  corrupt.medium_max_pages = NALLOC_CHUNK_PAGES + 1U;
  EXPECT_FALSE(nalloc_allocation_policy_record_is_canonical(&corrupt));

  EXPECT_EQ(
      nalloc_allocation_policy_route_checked(policy, 4096U, 0U, 16U).regime,
      NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(
      nalloc_allocation_policy_route_checked(policy, 4096U, 1U, 0U).regime,
      NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(
      nalloc_allocation_policy_route_checked(policy, 4096U, 1U, 24U).regime,
      NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(
      nalloc_allocation_policy_route_checked(policy, 16384U, 1U, 16U).regime,
      NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(nalloc_allocation_policy_route_checked(
                policy, 4096U, NALLOC_LARGE_ZONE_MAX_BYTES, 16U)
                .page_count,
            NALLOC_LARGE_ZONE_MAX_BYTES / NALLOC_ALLOCATION_POLICY_PAGE_BYTES);
  EXPECT_EQ(
      nalloc_allocation_policy_route_checked(
          policy, 4096U, std::size_t{NALLOC_LARGE_ZONE_MAX_BYTES} + 1U, 16U)
          .regime,
      NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(
      nalloc_allocation_policy_route_checked(
          policy, 4096U, 1U, std::size_t{NALLOC_LARGE_ZONE_MAX_BYTES} * 2U)
          .regime,
      NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(nalloc_allocation_policy_route_checked(
                policy, 4096U, std::numeric_limits<std::size_t>::max(), 16U)
                .regime,
            NALLOC_ALLOCATION_INVALID);
}

} // namespace
