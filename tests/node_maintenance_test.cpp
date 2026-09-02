#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/node_maintenance.h"
#include "test-support/node_maintenance_records.h"
#include "test-support/owner_registry_records.h"

namespace {

constexpr nalloc_retention_policy owner_policy{0U, 4096U, 16U, 8U, 0U};

nalloc_node_maintenance *reset_maintenance() {
  EXPECT_TRUE(nalloc_test_node_maintenance_reset(0U));
  return nalloc_test_node_maintenance(0U);
}

std::array<nalloc_owner_token, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
activate_owners(std::uint16_t count) {
  std::array<nalloc_owner_token, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX> tokens{};
  EXPECT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, count));
  for (std::uint16_t index = 0U; index < count; ++index) {
    EXPECT_EQ(
        nalloc_owner_registry_activate(nalloc_test_owner_registry_record(index),
                                       index, &tokens[index]),
        NALLOC_OWNER_REGISTRY_OK);
  }
  return tokens;
}

TEST(NodeMaintenance, ReusesColdRegistryLinesAndOneNodeLine) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(1U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);

  EXPECT_EQ(nalloc_test_node_maintenance_size(), NALLOC_NODE_MAINTENANCE_BYTES);
  EXPECT_EQ(nalloc_test_node_maintenance_alignment(), NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(sizeof(nalloc_node_maintenance_request),
            NALLOC_NODE_MAINTENANCE_REQUEST_BYTES);
  EXPECT_EQ(sizeof(nalloc_node_maintenance_report),
            NALLOC_NODE_MAINTENANCE_REPORT_BYTES);
  EXPECT_EQ(nalloc_test_owner_registry_record_size(),
            NALLOC_OWNER_REGISTRY_RECORD_BYTES);
  EXPECT_TRUE(
      nalloc_node_maintenance_atomics_are_lock_free(maintenance, owner));
  EXPECT_TRUE(nalloc_node_maintenance_is_canonical(maintenance, owner, 1U));
  EXPECT_TRUE(nalloc_owner_token_is_valid(tokens[0]));
}

TEST(NodeMaintenance, PublishesCollectsAndCompletesAReportRequest) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(3U);
  std::uint32_t generation = UINT32_MAX;

  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 900U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(generation, 1U);
  for (std::uint16_t index = 0U; index < 3U; ++index) {
    nalloc_node_maintenance_request request{};
    ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                  maintenance, nalloc_test_owner_registry_record(index),
                  tokens[index], &request),
              NALLOC_NODE_MAINTENANCE_READY);
    EXPECT_EQ(request.generation, generation);
    EXPECT_EQ(request.kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
    EXPECT_EQ(request.retained_page_limit, 900U);
    EXPECT_EQ(request.shared_retained_page_limit, 0U);
    EXPECT_EQ(request.owner_policy.maximum_pages_per_pass, 0U);
    ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                  nalloc_test_owner_registry_record(index), tokens[index],
                  &request, static_cast<std::uint16_t>(100U + index),
                  NALLOC_RETENTION_OK),
              NALLOC_NODE_MAINTENANCE_READY);
    EXPECT_EQ(nalloc_node_maintenance_owner_request_read(
                  maintenance, nalloc_test_owner_registry_record(index),
                  tokens[index], &request),
              NALLOC_NODE_MAINTENANCE_NO_REQUEST);
  }

  for (std::uint16_t index = 0U; index < 3U; ++index) {
    nalloc_node_maintenance_report report{};
    ASSERT_EQ(nalloc_node_maintenance_owner_report_read(
                  nalloc_test_owner_registry_record(index), tokens[index],
                  generation, &report),
              NALLOC_NODE_MAINTENANCE_READY);
    EXPECT_EQ(report.generation, generation);
    EXPECT_EQ(report.retained_pages, 100U + index);
    EXPECT_EQ(report.outcome, NALLOC_RETENTION_OK);
  }
  EXPECT_EQ(nalloc_node_maintenance_complete(maintenance, generation),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_maintenance_request request{};
  EXPECT_EQ(nalloc_node_maintenance_owner_request_read(
                maintenance, nalloc_test_owner_registry_record(0U), tokens[0],
                &request),
            NALLOC_NODE_MAINTENANCE_NO_REQUEST);
  EXPECT_EQ(nalloc_node_maintenance_complete(maintenance, generation),
            NALLOC_NODE_MAINTENANCE_READY);
}

TEST(NodeMaintenance, ReportRequestAcceptsOwnerActivatedAfterPublication) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, 1U));
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 128U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);

  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 0U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_node_maintenance_request request{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       token, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(request.kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
  EXPECT_EQ(request.generation, generation);
  ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                owner, token, &request, 32U, NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_maintenance_report report{};
  EXPECT_EQ(nalloc_node_maintenance_owner_report_read(owner, token, generation,
                                                      &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.retained_pages, 32U);
}

TEST(NodeMaintenance, PublishesPlannerLimitsForOwnerReclamation) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(2U);
  nalloc_owner_registry_record *const owners =
      nalloc_test_owner_registry_record(0U);
  const std::array policies{
      nalloc_retention_policy{64U, 4096U, 16U, 8U, 0U},
      nalloc_retention_policy{128U, 4096U, 16U, 8U, 0U},
  };
  std::uint32_t generation = UINT32_MAX;

  ASSERT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                maintenance, owners, 2U, 1000U, &owner_policy, policies.data(),
                700U, &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  for (std::uint16_t index = 0U; index < 2U; ++index) {
    nalloc_node_maintenance_request request{};
    ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                  maintenance, nalloc_test_owner_registry_record(index),
                  tokens[index], &request),
              NALLOC_NODE_MAINTENANCE_READY);
    EXPECT_EQ(request.kind, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
    EXPECT_EQ(request.retained_page_limit, 1000U);
    EXPECT_EQ(request.shared_retained_page_limit, 700U);
    EXPECT_EQ(request.owner_policy.retained_page_limit,
              policies[index].retained_page_limit);
    EXPECT_EQ(request.owner_policy.maximum_pages_per_pass,
              owner_policy.maximum_pages_per_pass);
    ASSERT_EQ(
        nalloc_node_maintenance_owner_report_publish(
            nalloc_test_owner_registry_record(index), tokens[index], &request,
            static_cast<std::uint16_t>(policies[index].retained_page_limit),
            index == 0U ? NALLOC_RETENTION_OK : NALLOC_RETENTION_PARTIAL),
        NALLOC_NODE_MAINTENANCE_READY);
  }
}

TEST(NodeMaintenance, CoordinatorReadsOneStableRequestSnapshot) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(1U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  nalloc_node_maintenance_request request{};
  ASSERT_EQ(nalloc_node_maintenance_request_read(maintenance, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(request.kind, NALLOC_NODE_MAINTENANCE_REQUEST_NONE);
  EXPECT_EQ(request.generation, 0U);

  const nalloc_retention_policy policy{17U, 4096U, 16U, 8U, 0U};
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                maintenance, owner, 1U, 99U, &owner_policy, &policy, 123U,
                &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_node_maintenance_request_read(maintenance, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(request.kind, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
  EXPECT_EQ(request.generation, generation);
  EXPECT_EQ(request.retained_page_limit, 99U);
  EXPECT_EQ(request.owner_policy.retained_page_limit, 0U);
  EXPECT_EQ(request.owner_policy.maximum_pages_per_pass, 4096U);
  EXPECT_EQ(request.shared_retained_page_limit, 123U);
  EXPECT_TRUE(nalloc_owner_token_is_valid(tokens[0]));
}

TEST(NodeMaintenance, PausedOwnerCannotDelayAnotherGeneration) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(2U);
  std::uint32_t first_generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 100U,
                                                           &first_generation),
            NALLOC_NODE_MAINTENANCE_READY);

  nalloc_node_maintenance_request first{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                maintenance, nalloc_test_owner_registry_record(0U), tokens[0],
                &first),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                nalloc_test_owner_registry_record(0U), tokens[0], &first, 10U,
                NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_maintenance_report missing{};
  EXPECT_EQ(nalloc_node_maintenance_owner_report_read(
                nalloc_test_owner_registry_record(1U), tokens[1],
                first_generation, &missing),
            NALLOC_NODE_MAINTENANCE_NO_REQUEST);

  std::uint32_t second_generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 80U,
                                                           &second_generation),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(second_generation, first_generation + 1U);
  nalloc_node_maintenance_request second{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                maintenance, nalloc_test_owner_registry_record(1U), tokens[1],
                &second),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(second.generation, second_generation);
  EXPECT_EQ(second.retained_page_limit, 80U);
}

TEST(NodeMaintenance, CollectsReportsAndChargesMissingOwnersConservatively) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, 3U));
  std::array<nalloc_owner_token, 2U> tokens{};
  for (std::uint16_t index = 0U;
       index < static_cast<std::uint16_t>(tokens.size()); ++index) {
    ASSERT_EQ(
        nalloc_owner_registry_activate(nalloc_test_owner_registry_record(index),
                                       index, &tokens[index]),
        NALLOC_OWNER_REGISTRY_OK);
  }
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 100U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_maintenance_request request{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                maintenance, nalloc_test_owner_registry_record(0U), tokens[0],
                &request),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                nalloc_test_owner_registry_record(0U), tokens[0], &request, 37U,
                NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_READY);

  std::array<nalloc_owner_retention, 3U> retention{};
  ASSERT_EQ(nalloc_node_maintenance_collect_owner_reports(
                maintenance, nalloc_test_owner_registry_record(0U), 0U, 3U,
                generation, retention.data()),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(retention[0].retained_pages, 37U);
  EXPECT_EQ(retention[0].eligible, 1U);
  EXPECT_EQ(retention[1].retained_pages, NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(retention[1].eligible, 0U);
  EXPECT_EQ(retention[2].retained_pages, 0U);
  EXPECT_EQ(retention[2].eligible, 0U);
}

TEST(NodeMaintenance, StableAbandonedReportRemainsChargedButIneligible) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(1U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 100U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_maintenance_request request{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       tokens[0], &request),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                owner, tokens[0], &request, 91U, NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_owner_registry_abandon(owner, tokens[0]),
            NALLOC_OWNER_REGISTRY_OK);

  nalloc_owner_retention retention{};
  ASSERT_EQ(nalloc_node_maintenance_collect_owner_reports(
                maintenance, owner, 0U, 1U, generation, &retention),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(retention.retained_pages, 91U);
  EXPECT_EQ(retention.eligible, 0U);
}

TEST(NodeMaintenance, CollectionUsesTheNodeGlobalFirstSlot) {
  constexpr std::uint16_t first_slot = 5U;
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(first_slot, 1U));
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(first_slot);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, first_slot, &token),
            NALLOC_OWNER_REGISTRY_OK);
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 100U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_maintenance_request request{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       token, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                owner, token, &request, 73U, NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_READY);

  nalloc_owner_retention retention{};
  ASSERT_EQ(nalloc_node_maintenance_collect_owner_reports(
                maintenance, owner, first_slot, 1U, generation, &retention),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(retention.retained_pages, 73U);
  EXPECT_EQ(retention.eligible, 1U);

  ASSERT_EQ(
      nalloc_node_maintenance_collect_owner_reports(
          maintenance, owner, first_slot - 1U, 1U, generation, &retention),
      NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(retention.retained_pages, NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(retention.eligible, 0U);
}

TEST(NodeMaintenance, CollectedReportsPlanAndPublishOneReclaimGeneration) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(2U);
  nalloc_owner_registry_record *const owners =
      nalloc_test_owner_registry_record(0U);
  std::uint32_t report_generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 250U,
                                                           &report_generation),
            NALLOC_NODE_MAINTENANCE_READY);
  for (std::uint16_t index = 0U; index < 2U; ++index) {
    nalloc_node_maintenance_request request{};
    ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                  maintenance, nalloc_test_owner_registry_record(index),
                  tokens[index], &request),
              NALLOC_NODE_MAINTENANCE_READY);
    ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                  nalloc_test_owner_registry_record(index), tokens[index],
                  &request, index == 0U ? 100U : 300U, NALLOC_RETENTION_OK),
              NALLOC_NODE_MAINTENANCE_READY);
  }

  std::array<nalloc_owner_retention, 2U> retention{};
  ASSERT_EQ(
      nalloc_node_maintenance_collect_owner_reports(
          maintenance, owners, 0U, 2U, report_generation, retention.data()),
      NALLOC_NODE_MAINTENANCE_READY);
  const nalloc_shared_retention shared{100U, 0U, 1U, {0U, 0U, 0U}};
  std::array<nalloc_retention_policy, 2U> policies{};
  std::uint32_t shared_limit = UINT32_MAX;
  std::uint64_t shortfall = UINT64_MAX;
  ASSERT_TRUE(nalloc_node_retention_plan(retention.data(), 2U, &shared, 250U,
                                         &owner_policy, policies.data(),
                                         &shared_limit, &shortfall));
  EXPECT_EQ(policies[0].retained_page_limit, 50U);
  EXPECT_EQ(policies[1].retained_page_limit, 150U);
  EXPECT_EQ(shared_limit, 50U);
  EXPECT_EQ(shortfall, 0U);

  std::uint32_t reclaim_generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                maintenance, owners, 2U, 250U, &owner_policy, policies.data(),
                shared_limit, &reclaim_generation),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(reclaim_generation, report_generation + 1U);
  for (std::uint16_t index = 0U; index < 2U; ++index) {
    nalloc_node_maintenance_request request{};
    ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                  maintenance, nalloc_test_owner_registry_record(index),
                  tokens[index], &request),
              NALLOC_NODE_MAINTENANCE_READY);
    EXPECT_EQ(request.owner_policy.retained_page_limit,
              policies[index].retained_page_limit);
    EXPECT_EQ(request.shared_retained_page_limit, shared_limit);
  }
}

TEST(NodeMaintenance, CollectsBoundedReclaimOutcomesWithoutWaiting) {
  constexpr std::uint16_t owner_count = 5U;
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(owner_count);
  nalloc_owner_registry_record *const owners =
      nalloc_test_owner_registry_record(0U);
  std::array<nalloc_retention_policy, owner_count> policies{};
  policies.fill(nalloc_retention_policy{0U, 4096U, 16U, 8U, 0U});
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                maintenance, owners, owner_count, 0U, &owner_policy,
                policies.data(), 0U, &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  constexpr std::array<nalloc_retention_outcome, owner_count> outcomes{
      NALLOC_RETENTION_OK, NALLOC_RETENTION_NO_WORK, NALLOC_RETENTION_PARTIAL,
      NALLOC_RETENTION_QUARANTINED, NALLOC_RETENTION_INVALID};
  for (std::uint16_t index = 0U; index < owner_count; ++index) {
    nalloc_node_maintenance_request request{};
    ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                  maintenance, nalloc_test_owner_registry_record(index),
                  tokens[index], &request),
              NALLOC_NODE_MAINTENANCE_READY);
    ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                  nalloc_test_owner_registry_record(index), tokens[index],
                  &request, static_cast<std::uint16_t>(10U + index),
                  outcomes[index]),
              NALLOC_NODE_MAINTENANCE_READY);
  }

  std::array<nalloc_owner_retention, owner_count> retention{};
  ASSERT_EQ(
      nalloc_node_maintenance_collect_owner_reports(
          maintenance, owners, 0U, owner_count, generation, retention.data()),
      NALLOC_NODE_MAINTENANCE_READY);
  for (std::uint16_t index = 0U; index < 3U; ++index) {
    EXPECT_EQ(retention[index].retained_pages, 10U + index);
    EXPECT_EQ(retention[index].protected_pages, 0U);
    EXPECT_EQ(retention[index].eligible, 1U);
  }
  EXPECT_EQ(retention[3].retained_pages, 13U);
  EXPECT_EQ(retention[3].protected_pages, 13U);
  EXPECT_EQ(retention[3].eligible, 0U);
  EXPECT_EQ(retention[4].retained_pages, NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(retention[4].protected_pages, 0U);
  EXPECT_EQ(retention[4].eligible, 0U);
}

TEST(NodeMaintenance, CollectionRejectsWrongGenerationWithoutOutputMutation) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(1U);
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 100U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_TRUE(nalloc_owner_token_is_valid(tokens[0]));
  nalloc_owner_retention retention{13U, 7U, 1U, {0U, 0U, 0U}};
  EXPECT_EQ(nalloc_node_maintenance_collect_owner_reports(
                maintenance, nalloc_test_owner_registry_record(0U), 0U, 1U,
                generation + 1U, &retention),
            NALLOC_NODE_MAINTENANCE_NO_REQUEST);
  EXPECT_EQ(retention.retained_pages, 13U);
  EXPECT_EQ(retention.protected_pages, 7U);
  EXPECT_EQ(retention.eligible, 1U);
}

TEST(NodeMaintenance, OwnerGenerationRejectsAReusedRegistrySlot) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(1U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  const nalloc_retention_policy policy{64U, 4096U, 16U, 8U, 0U};
  std::uint32_t generation = 0U;
  ASSERT_EQ(
      nalloc_node_maintenance_publish_reclaim_request(
          maintenance, owner, 1U, 64U, &owner_policy, &policy, 0U, &generation),
      NALLOC_NODE_MAINTENANCE_READY);

  ASSERT_EQ(nalloc_owner_registry_begin_close(owner, tokens[0],
                                              NALLOC_OWNER_REGISTRY_ACTIVE),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_finish_close(owner, tokens[0]),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_owner_token replacement{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 0U, &replacement),
            NALLOC_OWNER_REGISTRY_OK);

  nalloc_node_maintenance_request request{};
  EXPECT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       replacement, &request),
            NALLOC_NODE_MAINTENANCE_NO_REQUEST);
  EXPECT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       tokens[0], &request),
            NALLOC_NODE_MAINTENANCE_INVALID);
  nalloc_node_maintenance_report report{};
  EXPECT_EQ(nalloc_node_maintenance_owner_report_read(owner, tokens[0],
                                                      generation, &report),
            NALLOC_NODE_MAINTENANCE_NO_REQUEST);

  std::uint32_t replacement_generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                maintenance, owner, 1U, 64U, &owner_policy, &policy, 0U,
                &replacement_generation),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       replacement, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(request.generation, replacement_generation);
}

TEST(NodeMaintenance, ConcurrentReportsRemainTokenAndGenerationExact) {
  constexpr std::uint16_t owner_count = 64U;
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(owner_count);
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 4096U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);

  std::array<nalloc_node_maintenance_status, owner_count> statuses{};
  std::vector<std::thread> threads;
  threads.reserve(owner_count);
  for (std::uint16_t index = 0U; index < owner_count; ++index) {
    threads.emplace_back([&, index] {
      nalloc_node_maintenance_request request{};
      statuses[index] = nalloc_node_maintenance_owner_request_read(
          maintenance, nalloc_test_owner_registry_record(index), tokens[index],
          &request);
      if (statuses[index] == NALLOC_NODE_MAINTENANCE_READY) {
        statuses[index] = nalloc_node_maintenance_owner_report_publish(
            nalloc_test_owner_registry_record(index), tokens[index], &request,
            index, NALLOC_RETENTION_OK);
      }
    });
  }
  std::array<nalloc_owner_retention, owner_count> concurrent{};
  ASSERT_EQ(nalloc_node_maintenance_collect_owner_reports(
                maintenance, nalloc_test_owner_registry_record(0U), 0U,
                owner_count, generation, concurrent.data()),
            NALLOC_NODE_MAINTENANCE_READY);
  for (const nalloc_owner_retention retention : concurrent) {
    EXPECT_LE(retention.retained_pages, NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
    EXPECT_LE(retention.eligible, 1U);
  }
  for (auto &thread : threads) {
    thread.join();
  }
  std::array<nalloc_owner_retention, owner_count> complete{};
  ASSERT_EQ(nalloc_node_maintenance_collect_owner_reports(
                maintenance, nalloc_test_owner_registry_record(0U), 0U,
                owner_count, generation, complete.data()),
            NALLOC_NODE_MAINTENANCE_READY);
  for (std::uint16_t index = 0U; index < owner_count; ++index) {
    EXPECT_EQ(statuses[index], NALLOC_NODE_MAINTENANCE_READY);
    EXPECT_EQ(complete[index].retained_pages, index);
    EXPECT_EQ(complete[index].eligible, 1U);
    nalloc_node_maintenance_report report{};
    ASSERT_EQ(nalloc_node_maintenance_owner_report_read(
                  nalloc_test_owner_registry_record(index), tokens[index],
                  generation, &report),
              NALLOC_NODE_MAINTENANCE_READY);
    EXPECT_EQ(report.retained_pages, index);
  }
}

TEST(NodeMaintenance, ConcurrentPublicationNeverCombinesGenerations) {
  constexpr std::uint32_t publication_count = 10000U;
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(1U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  std::atomic<bool> publishing{true};
  std::atomic<bool> failed{false};

  std::thread publisher([&] {
    for (std::uint32_t index = 0U; index < publication_count; ++index) {
      const std::uint32_t expected_generation = index + 1U;
      const nalloc_retention_policy policy{
          static_cast<std::uint16_t>(index % 4097U),
          static_cast<std::uint16_t>(index % 4096U + 1U),
          1U,
          1U,
          0U,
      };
      const nalloc_retention_policy bounds{0U, policy.maximum_pages_per_pass,
                                           1U, 1U, 0U};
      std::uint32_t generation = 0U;
      if (nalloc_node_maintenance_publish_reclaim_request(
              maintenance, owner, 1U, expected_generation, &bounds, &policy,
              expected_generation * 2U,
              &generation) != NALLOC_NODE_MAINTENANCE_READY ||
          generation != expected_generation) {
        failed.store(true, std::memory_order_relaxed);
        break;
      }
    }
    publishing.store(false, std::memory_order_release);
  });

  do {
    nalloc_node_maintenance_request request{};
    const nalloc_node_maintenance_status status =
        nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                   tokens[0], &request);
    const bool combined_generations =
        status == NALLOC_NODE_MAINTENANCE_READY &&
        (request.retained_page_limit != request.generation ||
         request.shared_retained_page_limit != request.generation * 2U ||
         request.owner_policy.retained_page_limit !=
             (request.generation - 1U) % 4097U ||
         request.owner_policy.maximum_pages_per_pass !=
             (request.generation - 1U) % 4096U + 1U);
    if (combined_generations || status == NALLOC_NODE_MAINTENANCE_INVALID) {
      failed.store(true, std::memory_order_relaxed);
    }
  } while (publishing.load(std::memory_order_acquire));
  publisher.join();
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
}

TEST(NodeMaintenance, RejectsInvalidPublicationWithoutReplacingTheRequest) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(1U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 64U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_maintenance_request before{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       tokens[0], &before),
            NALLOC_NODE_MAINTENANCE_READY);

  nalloc_retention_policy invalid_policy{64U, 4096U, 16U, 8U, 0U};
  std::uint32_t unchanged_generation = UINT32_C(99);
  EXPECT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                maintenance, owner, 1U, 64U, &invalid_policy, &invalid_policy,
                0U, &unchanged_generation),
            NALLOC_NODE_MAINTENANCE_INVALID);
  EXPECT_EQ(unchanged_generation, 99U);
  nalloc_node_maintenance_request after{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       tokens[0], &after),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(after.generation, before.generation);
  EXPECT_EQ(after.kind, before.kind);

  EXPECT_EQ(nalloc_node_maintenance_publish_report_request(
                nullptr, 64U, &unchanged_generation),
            NALLOC_NODE_MAINTENANCE_INVALID);
  EXPECT_EQ(nalloc_node_maintenance_owner_report_publish(
                owner, tokens[0], &before,
                NALLOC_RETENTION_OWNER_PAGE_CAPACITY + 1U, NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_INVALID);
}

TEST(NodeMaintenance, ExhaustionAndCorruptionNeverWrapOrMutateOutput) {
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(1U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  const std::uint64_t exhausted =
      static_cast<std::uint64_t>(NALLOC_NODE_MAINTENANCE_GENERATION_MAX) << 32U;
  ASSERT_TRUE(nalloc_test_node_maintenance_force_request(0U, exhausted));
  std::uint32_t generation = UINT32_C(77);
  EXPECT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 64U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_GENERATION_EXHAUSTED);
  EXPECT_EQ(generation, 77U);

  ASSERT_TRUE(
      nalloc_test_node_maintenance_force_request(0U, UINT64_C(1) << 63U));
  EXPECT_FALSE(nalloc_node_maintenance_is_canonical(maintenance, owner, 1U));
  nalloc_node_maintenance_request request{};
  EXPECT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       tokens[0], &request),
            NALLOC_NODE_MAINTENANCE_INVALID);

  reset_maintenance();
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(maintenance, 64U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_TRUE(
      nalloc_test_node_maintenance_force_owner_report(0U, UINT64_C(1) << 63U));
  EXPECT_FALSE(nalloc_node_maintenance_is_canonical(maintenance, owner, 1U));
  EXPECT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       tokens[0], &request),
            NALLOC_NODE_MAINTENANCE_INVALID);
  nalloc_owner_retention retention{};
  ASSERT_EQ(nalloc_node_maintenance_collect_owner_reports(
                maintenance, owner, 0U, 1U, generation, &retention),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(retention.retained_pages, NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(retention.eligible, 0U);

  reset_maintenance();
  tokens = activate_owners(1U);
  const nalloc_retention_policy policy{64U, 4096U, 16U, 8U, 0U};
  ASSERT_EQ(
      nalloc_node_maintenance_publish_reclaim_request(
          maintenance, owner, 1U, 64U, &owner_policy, &policy, 0U, &generation),
      NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_TRUE(nalloc_test_node_maintenance_force_owner_page_limit(
      0U, UINT64_C(1) << 63U));
  EXPECT_FALSE(nalloc_node_maintenance_is_canonical(maintenance, owner, 1U));
  EXPECT_EQ(nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                       tokens[0], &request),
            NALLOC_NODE_MAINTENANCE_INVALID);
}

TEST(NodeMaintenance, PublishesAndCollectsAtTheCompleteOwnerCeiling) {
  constexpr std::uint16_t owner_count = NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX;
  nalloc_node_maintenance *const maintenance = reset_maintenance();
  auto tokens = activate_owners(owner_count);
  nalloc_owner_registry_record *const owners =
      nalloc_test_owner_registry_record(0U);
  std::array<nalloc_retention_policy, owner_count> policies{};
  policies.fill(nalloc_retention_policy{2048U, 4096U, 16U, 8U, 0U});
  std::uint32_t generation = 0U;

  ASSERT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                maintenance, owners, owner_count,
                NALLOC_NODE_RETENTION_PAGE_CAPACITY, &owner_policy,
                policies.data(), NALLOC_EXTENT_RETENTION_PAGE_CAPACITY,
                &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  for (const std::uint16_t index :
       {std::uint16_t{0U}, static_cast<std::uint16_t>(owner_count - 1U)}) {
    nalloc_node_maintenance_request request{};
    ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                  maintenance, nalloc_test_owner_registry_record(index),
                  tokens[index], &request),
              NALLOC_NODE_MAINTENANCE_READY);
    EXPECT_EQ(request.owner_policy.retained_page_limit, 2048U);
    EXPECT_EQ(request.shared_retained_page_limit,
              NALLOC_EXTENT_RETENTION_PAGE_CAPACITY);
  }
  EXPECT_TRUE(
      nalloc_node_maintenance_is_canonical(maintenance, owners, owner_count));

  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(
                maintenance, NALLOC_NODE_RETENTION_PAGE_CAPACITY, &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  for (std::uint16_t index = 0U; index < owner_count; ++index) {
    nalloc_node_maintenance_request request{};
    ASSERT_EQ(nalloc_node_maintenance_owner_request_read(
                  maintenance, nalloc_test_owner_registry_record(index),
                  tokens[index], &request),
              NALLOC_NODE_MAINTENANCE_READY);
    ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                  nalloc_test_owner_registry_record(index), tokens[index],
                  &request, index, NALLOC_RETENTION_OK),
              NALLOC_NODE_MAINTENANCE_READY);
  }
  std::array<nalloc_owner_retention, owner_count> retention{};
  ASSERT_EQ(
      nalloc_node_maintenance_collect_owner_reports(
          maintenance, owners, 0U, owner_count, generation, retention.data()),
      NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(retention.front().retained_pages, 0U);
  EXPECT_EQ(retention.front().eligible, 1U);
  EXPECT_EQ(retention.back().retained_pages, owner_count - 1U);
  EXPECT_EQ(retention.back().eligible, 1U);
}

} // namespace
