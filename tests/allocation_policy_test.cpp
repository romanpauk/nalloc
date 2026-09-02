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
  EXPECT_EQ(NALLOC_ALLOCATION_POLICY_DEFAULT_MEDIUM_MAX_BYTES /
                NALLOC_ALLOCATION_POLICY_PAGE_BYTES,
            long_medium->medium_max_pages);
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
          nalloc_allocation_policy_route(policy, size, alignment);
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

  auto route = nalloc_allocation_policy_route(
      short_medium, NALLOC_SIZE_CLASS_SMALL_LIMIT, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_SMALL);
  EXPECT_EQ(route.size_class.value, NALLOC_SIZE_CLASS_COUNT - 1U);

  route = nalloc_allocation_policy_route(
      short_medium, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
  EXPECT_EQ(route.page_count, 9U);
  EXPECT_FALSE(nalloc_class_id_is_valid(route.size_class));

  route = nalloc_allocation_policy_route(short_medium, medium_256k, 4096U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
  EXPECT_EQ(route.page_count, 64U);

  route = nalloc_allocation_policy_route(short_medium, medium_256k + 1U, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_LARGE);
  EXPECT_EQ(route.page_count, 65U);
  EXPECT_FALSE(nalloc_class_id_is_valid(route.size_class));
  route = nalloc_allocation_policy_route(long_medium, medium_256k + 1U, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
  EXPECT_EQ(route.page_count, 65U);

  route = nalloc_allocation_policy_route(long_medium, medium_1m, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_MEDIUM);
  EXPECT_EQ(route.page_count, 256U);
  route = nalloc_allocation_policy_route(long_medium, medium_1m + 1U, 16U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_LARGE);
  EXPECT_EQ(route.page_count, 257U);
  EXPECT_FALSE(nalloc_class_id_is_valid(route.size_class));

  route = nalloc_allocation_policy_route(long_medium, 16U, 8192U);
  EXPECT_EQ(route.regime, NALLOC_ALLOCATION_LARGE);
  EXPECT_EQ(route.page_count, 1U);
}

TEST(AllocationPolicy, ClassAndPageRoutesMatchDynamicRoutingExhaustively) {
  const auto *default_policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    const std::size_t size =
        nalloc_size_class_size(nalloc_size_class_record_for(size_class));
    const nalloc_allocation_route dynamic =
        nalloc_allocation_policy_route(default_policy, size, 16U);
    const nalloc_allocation_route direct =
        nalloc_allocation_policy_route_small(size_class);
    EXPECT_EQ(direct.regime, dynamic.regime);
    EXPECT_EQ(direct.size_class.value, dynamic.size_class.value);
    EXPECT_EQ(direct.page_count, dynamic.page_count);
  }

  constexpr std::uint32_t first_non_small_page =
      NALLOC_SIZE_CLASS_SMALL_LIMIT / NALLOC_ALLOCATION_POLICY_PAGE_BYTES + 1U;
  constexpr std::uint32_t maximum_page =
      NALLOC_EXTENT_MAX_BYTES / NALLOC_ALLOCATION_POLICY_PAGE_BYTES;
  for (std::uint8_t policy_id = 0U; policy_id < NALLOC_ALLOCATION_POLICY_COUNT;
       ++policy_id) {
    const auto *policy = nalloc_allocation_policy_record_for(policy_id);
    for (std::uint32_t page_count = first_non_small_page;
         page_count <= maximum_page; ++page_count) {
      const std::size_t size = static_cast<std::size_t>(page_count) *
                               NALLOC_ALLOCATION_POLICY_PAGE_BYTES;
      const nalloc_allocation_route dynamic =
          nalloc_allocation_policy_route(policy, size, 16U);
      const nalloc_allocation_route direct =
          nalloc_allocation_policy_route_pages(page_count,
                                               policy->medium_max_pages);
      ASSERT_EQ(direct.regime, dynamic.regime);
      ASSERT_EQ(direct.size_class.value, dynamic.size_class.value);
      ASSERT_EQ(direct.page_count, dynamic.page_count);
    }
  }
}

TEST(AllocationPolicy, TryBoundaryRejectsInvalidInputsAndRecords) {
  const auto *policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  EXPECT_EQ(nalloc_allocation_policy_try_record(0U),
            &nalloc_allocation_policy_records[0]);
  EXPECT_EQ(nalloc_allocation_policy_try_record(NALLOC_ALLOCATION_POLICY_COUNT),
            nullptr);
  EXPECT_FALSE(nalloc_allocation_policy_record_is_canonical(nullptr));

  nalloc_allocation_policy_record corrupt{0U};
  EXPECT_FALSE(nalloc_allocation_policy_record_is_canonical(&corrupt));
  corrupt.medium_max_pages = NALLOC_CHUNK_PAGES + 1U;
  EXPECT_FALSE(nalloc_allocation_policy_record_is_canonical(&corrupt));

  EXPECT_EQ(nalloc_allocation_policy_try_route(policy, 4096U, 0U, 16U).regime,
            NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(nalloc_allocation_policy_try_route(policy, 4096U, 1U, 0U).regime,
            NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(nalloc_allocation_policy_try_route(policy, 4096U, 1U, 24U).regime,
            NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(nalloc_allocation_policy_try_route(policy, 16384U, 1U, 16U).regime,
            NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(nalloc_allocation_policy_try_route(policy, 4096U,
                                               NALLOC_EXTENT_MAX_BYTES, 16U)
                .page_count,
            NALLOC_EXTENT_MAX_BYTES / NALLOC_ALLOCATION_POLICY_PAGE_BYTES);
  EXPECT_EQ(nalloc_allocation_policy_try_route(
                policy, 4096U, std::size_t{NALLOC_EXTENT_MAX_BYTES} + 1U, 16U)
                .regime,
            NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(nalloc_allocation_policy_try_route(
                policy, 4096U, 1U, std::size_t{NALLOC_EXTENT_MAX_BYTES} * 2U)
                .regime,
            NALLOC_ALLOCATION_INVALID);
  EXPECT_EQ(nalloc_allocation_policy_try_route(
                policy, 4096U, std::numeric_limits<std::size_t>::max(), 16U)
                .regime,
            NALLOC_ALLOCATION_INVALID);
}

} // namespace
