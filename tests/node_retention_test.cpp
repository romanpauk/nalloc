#include <algorithm>
#include <array>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/node_retention.h"

namespace {

constexpr nalloc_retention_policy pass_policy{0U, 4096U, 16U, 8U, 0U};

constexpr nalloc_owner_retention owner_retention(std::uint16_t retained,
                                                 std::uint16_t protected_pages,
                                                 bool eligible) {
  return {retained,
          protected_pages,
          static_cast<std::uint8_t>(eligible ? 1U : 0U),
          {0U, 0U, 0U}};
}

constexpr nalloc_shared_retention
shared_retention(std::uint32_t retained, std::uint32_t protected_pages,
                 bool eligible) {
  return {retained,
          protected_pages,
          static_cast<std::uint8_t>(eligible ? 1U : 0U),
          {0U, 0U, 0U}};
}

bool plan_owners(const nalloc_owner_retention *owners,
                 std::uint16_t owner_count, std::uint64_t retained_page_limit,
                 const nalloc_retention_policy *policy,
                 nalloc_retention_policy *owner_policies,
                 std::uint64_t *budget_shortfall_pages) {
  constexpr nalloc_shared_retention shared = shared_retention(0U, 0U, true);
  std::uint32_t shared_page_limit = UINT32_MAX;
  return nalloc_node_retention_plan(
             owners, owner_count, &shared, retained_page_limit, policy,
             owner_policies, &shared_page_limit, budget_shortfall_pages) &&
         shared_page_limit == 0U;
}

TEST(NodeRetention, UsesCompactCallerOwnedRecords) {
  EXPECT_EQ(sizeof(nalloc_owner_retention), NALLOC_OWNER_RETENTION_BYTES);
  EXPECT_EQ(sizeof(nalloc_shared_retention), NALLOC_SHARED_RETENTION_BYTES);
  EXPECT_EQ(NALLOC_NODE_OWNER_RETENTION_PAGE_CAPACITY, UINT64_C(16773120));
  EXPECT_EQ(NALLOC_NODE_RETENTION_PAGE_CAPACITY, UINT64_C(553644032));
}

TEST(NodeRetention, AcceptsAnEmptyNode) {
  std::uint64_t shortfall = UINT64_MAX;
  EXPECT_TRUE(plan_owners(nullptr, 0U, 0U, &pass_policy, nullptr, &shortfall));
  EXPECT_EQ(shortfall, 0U);
}

TEST(NodeRetention, BoundsOneOwnerBetweenItsFloorAndObservedPages) {
  const nalloc_owner_retention owner = owner_retention(128U, 16U, true);
  nalloc_retention_policy policy{};
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(plan_owners(&owner, 1U, 64U, &pass_policy, &policy, &shortfall));
  EXPECT_EQ(policy.retained_page_limit, 64U);
  EXPECT_EQ(shortfall, 0U);

  ASSERT_TRUE(plan_owners(&owner, 1U, 8U, &pass_policy, &policy, &shortfall));
  EXPECT_EQ(policy.retained_page_limit, 16U);
  EXPECT_EQ(shortfall, 8U);

  ASSERT_TRUE(plan_owners(&owner, 1U, 512U, &pass_policy, &policy, &shortfall));
  EXPECT_EQ(policy.retained_page_limit, 128U);
  EXPECT_EQ(shortfall, 0U);
}

TEST(NodeRetention, DistributesTheBudgetFromProtectedFloors) {
  const std::array owners{owner_retention(100U, 10U, true),
                          owner_retention(100U, 10U, true)};
  std::array<nalloc_retention_policy, owners.size()> policies{};
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(plan_owners(owners.data(),
                          static_cast<std::uint16_t>(owners.size()), 150U,
                          &pass_policy, policies.data(), &shortfall));
  EXPECT_EQ(policies[0].retained_page_limit, 75U);
  EXPECT_EQ(policies[1].retained_page_limit, 75U);
  EXPECT_EQ(shortfall, 0U);
  for (const auto &policy : policies) {
    EXPECT_EQ(policy.maximum_pages_per_pass,
              pass_policy.maximum_pages_per_pass);
    EXPECT_EQ(policy.minimum_run_pages, pass_policy.minimum_run_pages);
    EXPECT_EQ(policy.maximum_runs_per_pass, pass_policy.maximum_runs_per_pass);
    EXPECT_EQ(policy.reserved, 0U);
  }
}

TEST(NodeRetention, ChargesIneligibleOwnersAgainstTheNodeLimit) {
  const std::array owners{owner_retention(100U, 0U, false),
                          owner_retention(100U, 20U, true)};
  std::array<nalloc_retention_policy, owners.size()> policies{};
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(plan_owners(owners.data(),
                          static_cast<std::uint16_t>(owners.size()), 150U,
                          &pass_policy, policies.data(), &shortfall));
  EXPECT_EQ(policies[0].retained_page_limit, 100U);
  EXPECT_EQ(policies[1].retained_page_limit, 50U);
  EXPECT_EQ(shortfall, 0U);

  ASSERT_TRUE(plan_owners(owners.data(),
                          static_cast<std::uint16_t>(owners.size()), 80U,
                          &pass_policy, policies.data(), &shortfall));
  EXPECT_EQ(policies[0].retained_page_limit, 100U);
  EXPECT_EQ(policies[1].retained_page_limit, 20U);
  EXPECT_EQ(shortfall, 40U);
}

TEST(NodeRetention, AssignsRoundingInStableSlotOrder) {
  const std::array owners{owner_retention(1U, 0U, true),
                          owner_retention(1U, 0U, true),
                          owner_retention(1U, 0U, true)};
  std::array<nalloc_retention_policy, owners.size()> policies{};
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(plan_owners(owners.data(),
                          static_cast<std::uint16_t>(owners.size()), 2U,
                          &pass_policy, policies.data(), &shortfall));
  EXPECT_EQ(policies[0].retained_page_limit, 0U);
  EXPECT_EQ(policies[1].retained_page_limit, 1U);
  EXPECT_EQ(policies[2].retained_page_limit, 1U);
  EXPECT_EQ(shortfall, 0U);
}

TEST(NodeRetention, IncludesSharedPagesInTheSameApportionment) {
  const nalloc_owner_retention owner = owner_retention(100U, 10U, true);
  const nalloc_shared_retention shared = shared_retention(300U, 30U, true);
  nalloc_retention_policy policy{};
  std::uint32_t shared_page_limit = UINT32_MAX;
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(nalloc_node_retention_plan(&owner, 1U, &shared, 200U,
                                         &pass_policy, &policy,
                                         &shared_page_limit, &shortfall));
  EXPECT_EQ(policy.retained_page_limit, 50U);
  EXPECT_EQ(shared_page_limit, 150U);
  EXPECT_EQ(shortfall, 0U);
}

TEST(NodeRetention, PlansASharedOnlyNodeWithoutOwnerStorage) {
  const nalloc_shared_retention shared = shared_retention(300U, 30U, true);
  std::uint32_t shared_page_limit = UINT32_MAX;
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(nalloc_node_retention_plan(nullptr, 0U, &shared, 120U,
                                         &pass_policy, nullptr,
                                         &shared_page_limit, &shortfall));
  EXPECT_EQ(shared_page_limit, 120U);
  EXPECT_EQ(shortfall, 0U);
}

TEST(NodeRetention, ChargesIneligibleSharedPagesAgainstTheNodeLimit) {
  const nalloc_owner_retention owner = owner_retention(100U, 20U, true);
  const nalloc_shared_retention shared = shared_retention(300U, 30U, false);
  nalloc_retention_policy policy{};
  std::uint32_t shared_page_limit = UINT32_MAX;
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(nalloc_node_retention_plan(&owner, 1U, &shared, 350U,
                                         &pass_policy, &policy,
                                         &shared_page_limit, &shortfall));
  EXPECT_EQ(policy.retained_page_limit, 50U);
  EXPECT_EQ(shared_page_limit, 300U);
  EXPECT_EQ(shortfall, 0U);

  ASSERT_TRUE(nalloc_node_retention_plan(&owner, 1U, &shared, 80U, &pass_policy,
                                         &policy, &shared_page_limit,
                                         &shortfall));
  EXPECT_EQ(policy.retained_page_limit, 20U);
  EXPECT_EQ(shared_page_limit, 300U);
  EXPECT_EQ(shortfall, 240U);
}

TEST(NodeRetention, AssignsFinalRoundingShareToTheSharedPool) {
  const std::array owners{owner_retention(1U, 0U, true),
                          owner_retention(1U, 0U, true)};
  const nalloc_shared_retention shared = shared_retention(1U, 0U, true);
  std::array<nalloc_retention_policy, owners.size()> policies{};
  std::uint32_t shared_page_limit = UINT32_MAX;
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(nalloc_node_retention_plan(
      owners.data(), static_cast<std::uint16_t>(owners.size()), &shared, 2U,
      &pass_policy, policies.data(), &shared_page_limit, &shortfall));
  EXPECT_EQ(policies[0].retained_page_limit, 0U);
  EXPECT_EQ(policies[1].retained_page_limit, 1U);
  EXPECT_EQ(shared_page_limit, 1U);
  EXPECT_EQ(shortfall, 0U);
}

TEST(NodeRetention, PreservesTheBudgetAcrossOwnerPermutations) {
  constexpr std::array source{
      owner_retention(3U, 0U, true), owner_retention(5U, 1U, true),
      owner_retention(9U, 2U, true), owner_retention(17U, 3U, true)};
  std::array<std::size_t, source.size()> order{0U, 1U, 2U, 3U};
  do {
    std::array<nalloc_owner_retention, source.size()> owners{};
    std::array<nalloc_retention_policy, source.size()> policies{};
    for (std::size_t index = 0U; index < order.size(); ++index) {
      owners[index] = source[order[index]];
    }
    std::uint64_t shortfall = UINT64_MAX;
    ASSERT_TRUE(plan_owners(owners.data(),
                            static_cast<std::uint16_t>(owners.size()), 20U,
                            &pass_policy, policies.data(), &shortfall));
    std::uint64_t retained_target = 0U;
    for (std::size_t index = 0U; index < owners.size(); ++index) {
      retained_target += policies[index].retained_page_limit;
      EXPECT_GE(policies[index].retained_page_limit,
                owners[index].protected_pages);
      EXPECT_LE(policies[index].retained_page_limit,
                owners[index].retained_pages);
    }
    EXPECT_EQ(retained_target, 20U);
    EXPECT_EQ(shortfall, 0U);
  } while (std::next_permutation(order.begin(), order.end()));
}

TEST(NodeRetention, RejectsInvalidInputBeforeWritingOutput) {
  nalloc_owner_retention owner = owner_retention(64U, 16U, true);
  nalloc_shared_retention shared = shared_retention(128U, 32U, true);
  const nalloc_retention_policy sentinel{7U, 8U, 2U, 1U, 0U};
  nalloc_retention_policy policy = sentinel;
  std::uint32_t shared_page_limit = UINT32_C(77);
  std::uint64_t shortfall = UINT64_C(99);
  const auto unchanged = [&] {
    EXPECT_EQ(policy.retained_page_limit, sentinel.retained_page_limit);
    EXPECT_EQ(policy.maximum_pages_per_pass, sentinel.maximum_pages_per_pass);
    EXPECT_EQ(policy.minimum_run_pages, sentinel.minimum_run_pages);
    EXPECT_EQ(policy.maximum_runs_per_pass, sentinel.maximum_runs_per_pass);
    EXPECT_EQ(shared_page_limit, 77U);
    EXPECT_EQ(shortfall, 99U);
  };

  owner.protected_pages = 65U;
  EXPECT_FALSE(plan_owners(&owner, 1U, 64U, &pass_policy, &policy, &shortfall));
  unchanged();

  owner = owner_retention(64U, 16U, true);
  owner.eligible = UINT8_C(2);
  EXPECT_FALSE(plan_owners(&owner, 1U, 64U, &pass_policy, &policy, &shortfall));
  unchanged();

  owner = owner_retention(64U, 16U, true);
  owner.reserved[2] = UINT8_C(1);
  EXPECT_FALSE(plan_owners(&owner, 1U, 64U, &pass_policy, &policy, &shortfall));
  unchanged();

  const nalloc_retention_policy nonzero_target{1U, 4096U, 16U, 8U, 0U};
  EXPECT_FALSE(
      plan_owners(&owner, 1U, 64U, &nonzero_target, &policy, &shortfall));
  unchanged();

  EXPECT_FALSE(plan_owners(&owner, 1U,
                           NALLOC_NODE_RETENTION_PAGE_CAPACITY + UINT64_C(1),
                           &pass_policy, &policy, &shortfall));
  unchanged();

  EXPECT_FALSE(
      plan_owners(&owner,
                  static_cast<std::uint16_t>(
                      NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX + UINT16_C(1)),
                  64U, &pass_policy, &policy, &shortfall));
  unchanged();

  owner = owner_retention(
      static_cast<std::uint16_t>(NALLOC_RETENTION_OWNER_PAGE_CAPACITY + 1U), 0U,
      true);
  EXPECT_FALSE(plan_owners(&owner, 1U, 64U, &pass_policy, &policy, &shortfall));
  unchanged();

  owner = owner_retention(64U, 16U, true);
  shared.protected_pages = 129U;
  EXPECT_FALSE(nalloc_node_retention_plan(&owner, 1U, &shared, 64U,
                                          &pass_policy, &policy,
                                          &shared_page_limit, &shortfall));
  unchanged();

  shared = shared_retention(128U, 32U, true);
  shared.eligible = UINT8_C(2);
  EXPECT_FALSE(nalloc_node_retention_plan(&owner, 1U, &shared, 64U,
                                          &pass_policy, &policy,
                                          &shared_page_limit, &shortfall));
  unchanged();

  shared = shared_retention(128U, 32U, true);
  shared.reserved[0] = UINT8_C(1);
  EXPECT_FALSE(nalloc_node_retention_plan(&owner, 1U, &shared, 64U,
                                          &pass_policy, &policy,
                                          &shared_page_limit, &shortfall));
  unchanged();

  shared = shared_retention(NALLOC_EXTENT_RETENTION_PAGE_CAPACITY + UINT32_C(1),
                            0U, true);
  EXPECT_FALSE(nalloc_node_retention_plan(&owner, 1U, &shared, 64U,
                                          &pass_policy, &policy,
                                          &shared_page_limit, &shortfall));
  unchanged();

  shared = shared_retention(128U, 32U, true);
  EXPECT_FALSE(nalloc_node_retention_plan(&owner, 1U, nullptr, 64U,
                                          &pass_policy, &policy,
                                          &shared_page_limit, &shortfall));
  unchanged();

  EXPECT_FALSE(nalloc_node_retention_plan(
      &owner, 1U, &shared, 64U, &pass_policy, &policy, nullptr, &shortfall));
  unchanged();
}

TEST(NodeRetention, MatchesAnIndependentRepeatedAdditionModel) {
  constexpr std::size_t owner_capacity = 32U;
  std::array<nalloc_owner_retention, owner_capacity> owners{};
  std::array<nalloc_retention_policy, owner_capacity> policies{};
  std::array<std::uint16_t, owner_capacity> expected{};
  std::uint32_t random_word = UINT32_C(0x51a7e);
  const auto next_random = [&random_word] {
    random_word = random_word * UINT32_C(1664525) + UINT32_C(1013904223);
    return random_word;
  };

  for (unsigned int repetition = 0U; repetition < 500U; ++repetition) {
    const auto owner_count =
        static_cast<std::uint16_t>(1U + next_random() % 32U);
    std::uint64_t total_retained = 0U;
    std::uint64_t ineligible_pages = 0U;
    std::uint64_t eligible_pages = 0U;
    std::uint64_t protected_pages = 0U;
    std::uint64_t surplus_pages = 0U;
    for (std::uint16_t index = 0U; index < owner_count; ++index) {
      const auto retained = static_cast<std::uint16_t>(next_random() % 129U);
      const auto protected_count = static_cast<std::uint16_t>(
          retained == 0U ? 0U : next_random() % (retained + 1U));
      const bool eligible = (next_random() & 3U) != 0U;
      owners[index] = owner_retention(retained, protected_count, eligible);
      total_retained += retained;
      if (eligible) {
        eligible_pages += retained;
        protected_pages += protected_count;
        surplus_pages += retained - protected_count;
      } else {
        ineligible_pages += retained;
      }
    }
    const std::uint32_t shared_retained = next_random() % 2049U;
    const std::uint32_t shared_protected =
        shared_retained == 0U ? 0U : next_random() % (shared_retained + 1U);
    const bool shared_eligible = (next_random() & 3U) != 0U;
    const nalloc_shared_retention shared =
        shared_retention(shared_retained, shared_protected, shared_eligible);
    total_retained += shared_retained;
    if (shared_eligible) {
      eligible_pages += shared_retained;
      protected_pages += shared_protected;
      surplus_pages += shared_retained - shared_protected;
    } else {
      ineligible_pages += shared_retained;
    }
    const std::uint64_t node_limit = next_random() % (total_retained + 65U);
    const std::uint64_t eligible_limit =
        node_limit > ineligible_pages ? node_limit - ineligible_pages : 0U;
    const std::uint64_t apportioned_limit =
        std::min(eligible_pages, eligible_limit);
    const std::uint64_t distributable =
        protected_pages < apportioned_limit
            ? apportioned_limit - protected_pages
            : 0U;

    std::uint64_t remainder = 0U;
    for (std::uint16_t index = 0U; index < owner_count; ++index) {
      const auto owner = owners[index];
      if (owner.eligible == 0U) {
        expected[index] = owner.retained_pages;
        continue;
      }
      std::uint16_t share = 0U;
      const auto surplus = static_cast<std::uint16_t>(owner.retained_pages -
                                                      owner.protected_pages);
      for (std::uint16_t page = 0U; page < surplus; ++page) {
        remainder += distributable;
        if (surplus_pages != 0U && remainder >= surplus_pages) {
          remainder -= surplus_pages;
          ++share;
        }
      }
      expected[index] =
          static_cast<std::uint16_t>(owner.protected_pages + share);
    }
    std::uint32_t expected_shared = shared.retained_pages;
    if (shared.eligible != 0U) {
      std::uint32_t share = 0U;
      const std::uint32_t surplus =
          shared.retained_pages - shared.protected_pages;
      for (std::uint32_t page = 0U; page < surplus; ++page) {
        remainder += distributable;
        if (surplus_pages != 0U && remainder >= surplus_pages) {
          remainder -= surplus_pages;
          ++share;
        }
      }
      expected_shared = shared.protected_pages + share;
    }

    std::uint32_t shared_page_limit = UINT32_MAX;
    std::uint64_t shortfall = UINT64_MAX;
    ASSERT_TRUE(nalloc_node_retention_plan(
        owners.data(), owner_count, &shared, node_limit, &pass_policy,
        policies.data(), &shared_page_limit, &shortfall));
    for (std::uint16_t index = 0U; index < owner_count; ++index) {
      EXPECT_EQ(policies[index].retained_page_limit, expected[index]);
    }
    EXPECT_EQ(shared_page_limit, expected_shared);
    const std::uint64_t minimum_pages = ineligible_pages + protected_pages;
    EXPECT_EQ(shortfall,
              minimum_pages > node_limit ? minimum_pages - node_limit : 0U);
  }
}

TEST(NodeRetention, HandlesTheProductionOwnerCeiling) {
  std::array<nalloc_owner_retention, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      owners{};
  std::array<nalloc_retention_policy, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      policies{};
  owners.fill(owner_retention(NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 0U, true));
  const std::uint64_t node_limit =
      NALLOC_NODE_OWNER_RETENTION_PAGE_CAPACITY / 2U;
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(plan_owners(owners.data(), NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX,
                          node_limit, &pass_policy, policies.data(),
                          &shortfall));
  std::uint64_t retained_target = 0U;
  for (const auto &policy : policies) {
    retained_target += policy.retained_page_limit;
  }
  EXPECT_EQ(retained_target, node_limit);
  EXPECT_EQ(shortfall, 0U);
}

TEST(NodeRetention, HandlesTheCombinedProductionCeiling) {
  std::array<nalloc_owner_retention, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      owners{};
  std::array<nalloc_retention_policy, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      policies{};
  owners.fill(owner_retention(NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 0U, true));
  const nalloc_shared_retention shared =
      shared_retention(NALLOC_EXTENT_RETENTION_PAGE_CAPACITY, 0U, true);
  const std::uint64_t node_limit = NALLOC_NODE_RETENTION_PAGE_CAPACITY / 2U;
  std::uint32_t shared_page_limit = UINT32_MAX;
  std::uint64_t shortfall = UINT64_MAX;

  ASSERT_TRUE(nalloc_node_retention_plan(
      owners.data(), NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX, &shared, node_limit,
      &pass_policy, policies.data(), &shared_page_limit, &shortfall));
  std::uint64_t retained_target = shared_page_limit;
  for (const auto &policy : policies) {
    retained_target += policy.retained_page_limit;
  }
  EXPECT_EQ(retained_target, node_limit);
  EXPECT_EQ(shortfall, 0U);
}

} // namespace
