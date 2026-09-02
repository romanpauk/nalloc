#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/node_reclamation.h"
#include "test-support/node_maintenance_records.h"
#include "test-support/owner_registry_records.h"
#include "tests/extent_reclaim_vm.h"

namespace {

using nalloc_test::extent_reclaim_backend;
using nalloc_test::ExtentReclaimVm;

constexpr nalloc_retention_policy owner_policy{0U, 4096U, 16U, 8U, 0U};

class NodeReclamationPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_extent_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED ||
        !nalloc_test_node_maintenance_reset(0U)) {
      return;
    }
    runtime_ = {&layout_, &pool_, backend_};
    maintenance_ = nalloc_test_node_maintenance(0U);
    ready_ = nalloc_page_slot_runtime_is_canonical(&runtime_) &&
             maintenance_ != nullptr &&
             nalloc_extent_retention_cursor_initialize(&runtime_, &cursor_);
  }

  void TearDown() override {
    if (nalloc_extent_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_extent_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_runtime() {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap node reclamation runtime";
    }
  }

  nalloc_node_reclamation_policy policy(std::uint64_t retained_pages) const {
    return nalloc_node_reclamation_policy{
        retained_pages,
        owner_policy,
        nalloc_extent_retention_policy{8192U, UINT16_MAX, 8U, 0U},
    };
  }

  nalloc_node_maintenance_status
  step(const nalloc_page_slot_runtime *runtime,
       const nalloc_node_reclamation_policy &selected,
       nalloc_owner_registry_record *owners, std::uint16_t owner_count,
       nalloc_owner_retention *observations, nalloc_retention_policy *policies,
       nalloc_node_reclamation_report *report) {
    return nalloc_node_reclamation_step(maintenance_, owners, 0U, owner_count,
                                        runtime, &selected, observations,
                                        policies, &cursor_, report);
  }

  nalloc_page_id retire_extent() {
    nalloc_page_slot_cursor slab{};
    EXPECT_TRUE(nalloc_page_slot_cursor_initialize(&slab));
    constexpr std::uint32_t pages = 8192U;
    const std::size_t target_bytes = pages * layout_.page_size;
    const std::size_t size = target_bytes - 1U;
    std::uintptr_t address = 0U;
    EXPECT_EQ(nalloc_page_slot_transition(
                  &runtime_, nalloc_owner_token_make(1U), &slab, target_bytes,
                  NALLOC_PAGE_BACKING_PREFER_HUGE, pages, size,
                  layout_.page_size, &address)
                  .outcome,
              NALLOC_PAGE_SLOT_OK);
    const nalloc_page_id anchor = nalloc_slab_ref_page(slab.container);
    EXPECT_EQ(nalloc_page_slot_try_deallocate(
                  &runtime_, nalloc_owner_token_make(1U), address)
                  .outcome,
              NALLOC_PAGE_SLOT_OK);
    bool has_live = true;
    EXPECT_EQ(nalloc_page_slot_reconcile_owner(
                  &runtime_, nalloc_owner_token_make(1U), &slab, &has_live)
                  .outcome,
              NALLOC_PAGE_SLOT_OK);
    EXPECT_FALSE(has_live);
    EXPECT_EQ(nalloc_vm_protect(
                  backend_,
                  nalloc_geometry_page_address(&layout_.geometry, anchor),
                  target_bytes, NALLOC_VM_ACCESS_NONE),
              NALLOC_VM_OK);
    return anchor;
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_extent_pool pool_{};
  nalloc_page_slot_runtime runtime_{};
  nalloc_node_maintenance *maintenance_{};
  nalloc_extent_retention_cursor cursor_{};
  bool ready_{};
};

TEST_F(NodeReclamationPlatform, EmptyNodePublishesReportsAndCompletesFresh) {
  require_runtime();
  EXPECT_EQ(sizeof(nalloc_node_reclamation_policy), 24U);
  EXPECT_EQ(sizeof(nalloc_node_reclamation_report), 48U);
  const nalloc_node_reclamation_policy selected = policy(0U);
  nalloc_node_reclamation_report report{};

  ASSERT_EQ(step(&runtime_, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
  EXPECT_EQ(report.generation, 1U);

  ASSERT_EQ(step(&runtime_, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_NONE);
  EXPECT_EQ(report.generation, 1U);
  EXPECT_EQ(report.observed_retained_pages, 0U);
}

TEST_F(NodeReclamationPlatform, OwnerPlanIsResampledBeforeCompletion) {
  require_runtime();
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, 1U));
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 0U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  std::array<nalloc_owner_retention, 1U> observations{};
  std::array<nalloc_retention_policy, 1U> policies{};
  const nalloc_node_reclamation_policy selected = policy(50U);
  nalloc_node_reclamation_report report{};

  ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_maintenance_request request{};
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance_, owner,
                                                       token, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                owner, token, &request, 100U, NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_READY);

  ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
  EXPECT_EQ(report.generation, 2U);
  EXPECT_EQ(report.observed_retained_pages, 100U);
  EXPECT_EQ(policies[0].retained_page_limit, 50U);
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance_, owner,
                                                       token, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(request.owner_policy.retained_page_limit, 50U);
  ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                owner, token, &request, 50U, NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_READY);

  ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(observations[0].retained_pages, 50U);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
  EXPECT_EQ(report.generation, 3U);
  ASSERT_EQ(nalloc_node_maintenance_owner_request_read(maintenance_, owner,
                                                       token, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_node_maintenance_owner_report_publish(
                owner, token, &request, 50U, NALLOC_RETENTION_OK),
            NALLOC_NODE_MAINTENANCE_READY);

  ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_NONE);
  EXPECT_EQ(report.observed_retained_pages, 50U);
}

TEST_F(NodeReclamationPlatform, PausedOwnerIsChargedAndNeverAwaited) {
  require_runtime();
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, 1U));
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 0U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  std::array<nalloc_owner_retention, 1U> observations{};
  std::array<nalloc_retention_policy, 1U> policies{};
  const nalloc_node_reclamation_policy selected = policy(0U);
  nalloc_node_reclamation_report report{};

  ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
  EXPECT_EQ(report.observed_retained_pages,
            NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(report.budget_shortfall_pages,
            NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(policies[0].retained_page_limit,
            NALLOC_RETENTION_OWNER_PAGE_CAPACITY);

  ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
  EXPECT_EQ(observations[0].retained_pages,
            NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_TRUE(nalloc_owner_token_is_valid(token));
}

TEST_F(NodeReclamationPlatform, SharedExtentIsReclaimedInOneBoundedPass) {
  require_runtime();
  ASSERT_TRUE(nalloc_page_id_is_valid(retire_extent()));
  const nalloc_node_reclamation_policy selected = policy(0U);
  nalloc_node_reclamation_report report{};

  ASSERT_EQ(step(&runtime_, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(step(&runtime_, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
  EXPECT_EQ(report.shared_retained_pages, 8192U);
  EXPECT_EQ(report.shared_retained_page_limit, 0U);
  EXPECT_EQ(report.shared_reclamation.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(report.shared_reclamation.reclaimed_pages, 8192U);
  EXPECT_LE(report.shared_reclamation.reclaim_calls, 8U);

  ASSERT_EQ(step(&runtime_, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
  ASSERT_EQ(step(&runtime_, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_NONE);
  EXPECT_EQ(report.shared_retained_pages, 0U);
}

TEST_F(NodeReclamationPlatform, SharedQuarantineBecomesAProtectedShortfall) {
  require_runtime();
  ASSERT_TRUE(nalloc_page_id_is_valid(retire_extent()));
  ExtentReclaimVm vm{backend_};
  vm.decommit_status = NALLOC_VM_OUT_OF_MEMORY;
  const nalloc_vm_backend wrapped = extent_reclaim_backend(vm);
  const nalloc_page_slot_runtime runtime{&layout_, &pool_, &wrapped};
  const nalloc_node_reclamation_policy selected = policy(0U);
  nalloc_node_reclamation_report report{};

  ASSERT_EQ(step(&runtime, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(step(&runtime, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.shared_reclamation.outcome, NALLOC_RETENTION_QUARANTINED);
  EXPECT_EQ(vm.decommit_calls, 1U);

  ASSERT_EQ(step(&runtime, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
  ASSERT_EQ(step(&runtime, selected, nullptr, 0U, nullptr, nullptr, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
  EXPECT_EQ(report.shared_retained_pages, 8192U);
  EXPECT_EQ(report.shared_retained_page_limit, 8192U);
  EXPECT_EQ(report.budget_shortfall_pages, 8192U);
  EXPECT_EQ(report.shared_reclamation.outcome, NALLOC_RETENTION_NO_WORK);
  EXPECT_EQ(vm.decommit_calls, 1U);
}

TEST_F(NodeReclamationPlatform, ConcurrentOwnerCannotBlockCoordinatorSteps) {
  require_runtime();
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, 1U));
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 0U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  std::array<nalloc_owner_retention, 1U> observations{};
  std::array<nalloc_retention_policy, 1U> policies{};
  const nalloc_node_reclamation_policy selected = policy(0U);
  nalloc_node_reclamation_report report{};
  ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_READY);

  std::atomic_bool run{true};
  std::atomic_bool owner_ok{true};
  std::thread owner_thread([&] {
    while (run.load(std::memory_order_relaxed)) {
      nalloc_node_maintenance_request request{};
      const nalloc_node_maintenance_status read =
          nalloc_node_maintenance_owner_request_read(maintenance_, owner, token,
                                                     &request);
      if (read == NALLOC_NODE_MAINTENANCE_READY) {
        const std::uint16_t retained =
            request.kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT ? 100U : 0U;
        if (nalloc_node_maintenance_owner_report_publish(
                owner, token, &request, retained, NALLOC_RETENTION_OK) !=
            NALLOC_NODE_MAINTENANCE_READY) {
          owner_ok.store(false, std::memory_order_relaxed);
          break;
        }
      } else if (read == NALLOC_NODE_MAINTENANCE_INVALID) {
        owner_ok.store(false, std::memory_order_relaxed);
        break;
      }
    }
  });

  for (std::uint8_t iteration = 0U; iteration < 16U; ++iteration) {
    ASSERT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                   policies.data(), &report),
              NALLOC_NODE_MAINTENANCE_READY);
  }
  run.store(false, std::memory_order_relaxed);
  owner_thread.join();
  EXPECT_TRUE(owner_ok.load(std::memory_order_relaxed));
  EXPECT_TRUE(report.request_kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT ||
              report.request_kind == NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
}

TEST_F(NodeReclamationPlatform, InvalidInputDoesNotMutateOutput) {
  require_runtime();
  const nalloc_node_reclamation_policy selected = policy(0U);
  nalloc_node_reclamation_report published{};
  ASSERT_EQ(
      step(&runtime_, selected, nullptr, 0U, nullptr, nullptr, &published),
      NALLOC_NODE_MAINTENANCE_READY);
  nalloc_node_reclamation_report report{
      11U,
      12U,
      nalloc_extent_retention_report{1U, 2U, 3U, 4U, NALLOC_RETENTION_PARTIAL,
                                     NALLOC_VM_OK, 0U},
      13U,
      14U,
      15U,
      NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM,
      {0U, 0U, 0U},
  };
  const nalloc_node_reclamation_report unchanged = report;
  EXPECT_EQ(nalloc_node_reclamation_step(maintenance_, nullptr, 0U, 0U,
                                         &runtime_, &selected, nullptr, nullptr,
                                         nullptr, &report),
            NALLOC_NODE_MAINTENANCE_INVALID);
  EXPECT_EQ(report.generation, unchanged.generation);
  EXPECT_EQ(report.observed_retained_pages, unchanged.observed_retained_pages);
  EXPECT_EQ(report.request_kind, unchanged.request_kind);
}

TEST_F(NodeReclamationPlatform, GenerationExhaustionClearsPendingWork) {
  require_runtime();
  ASSERT_TRUE(nalloc_test_owner_registry_record_range_reset(0U, 1U));
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, 0U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  const std::uint64_t exhausted_report =
      (static_cast<std::uint64_t>(NALLOC_NODE_MAINTENANCE_GENERATION_MAX)
       << 32U) |
      (static_cast<std::uint64_t>(NALLOC_NODE_MAINTENANCE_REQUEST_REPORT)
       << 30U);
  ASSERT_TRUE(nalloc_test_node_maintenance_force_request(0U, exhausted_report));
  std::array<nalloc_owner_retention, 1U> observations{};
  std::array<nalloc_retention_policy, 1U> policies{};
  const nalloc_node_reclamation_policy selected = policy(0U);
  nalloc_node_reclamation_report report{};
  EXPECT_EQ(step(&runtime_, selected, owner, 1U, observations.data(),
                 policies.data(), &report),
            NALLOC_NODE_MAINTENANCE_GENERATION_EXHAUSTED);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_NONE);
  EXPECT_EQ(report.generation, NALLOC_NODE_MAINTENANCE_GENERATION_MAX);
  EXPECT_EQ(report.observed_retained_pages,
            NALLOC_RETENTION_OWNER_PAGE_CAPACITY);

  nalloc_node_maintenance_request request{};
  ASSERT_EQ(nalloc_node_maintenance_request_read(maintenance_, &request),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(request.kind, NALLOC_NODE_MAINTENANCE_REQUEST_NONE);
  EXPECT_EQ(request.generation, NALLOC_NODE_MAINTENANCE_GENERATION_MAX);
  EXPECT_TRUE(nalloc_owner_token_is_valid(token));
}

} // namespace
