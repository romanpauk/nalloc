#include <array>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/process_runtime.h"

namespace {

struct FailingPlatformVm {
  const nalloc_vm_backend *platform{nalloc_vm_platform_backend()};
  unsigned int reserve_calls{};
  unsigned int release_calls{};
  unsigned int failed_reserve_call{};
  unsigned int failed_release_call{};
  unsigned int commit_calls{};
  std::size_t committed_bytes{};

  static nalloc_vm_status query(void *context, nalloc_vm_info *info) {
    auto &vm = *static_cast<FailingPlatformVm *>(context);
    return vm.platform->query(vm.platform->context, info);
  }

  static nalloc_vm_status reserve(void *context, std::size_t bytes,
                                  std::size_t alignment,
                                  nalloc_vm_region *region) {
    auto &vm = *static_cast<FailingPlatformVm *>(context);
    ++vm.reserve_calls;
    if (vm.reserve_calls == vm.failed_reserve_call) {
      return NALLOC_VM_OUT_OF_MEMORY;
    }
    return vm.platform->reserve(vm.platform->context, bytes, alignment, region);
  }

  static nalloc_vm_status commit(void *context, std::uintptr_t address,
                                 std::size_t bytes) {
    auto &vm = *static_cast<FailingPlatformVm *>(context);
    const nalloc_vm_status status =
        vm.platform->commit(vm.platform->context, address, bytes);
    if (status == NALLOC_VM_OK) {
      ++vm.commit_calls;
      vm.committed_bytes += bytes;
    }
    return status;
  }

  static nalloc_vm_status decommit(void *context, std::uintptr_t address,
                                   std::size_t bytes) {
    auto &vm = *static_cast<FailingPlatformVm *>(context);
    return vm.platform->decommit(vm.platform->context, address, bytes);
  }

  static nalloc_vm_status discard(void *context, std::uintptr_t address,
                                  std::size_t bytes) {
    auto &vm = *static_cast<FailingPlatformVm *>(context);
    return vm.platform->discard(vm.platform->context, address, bytes);
  }

  static nalloc_vm_status protect(void *context, std::uintptr_t address,
                                  std::size_t bytes, nalloc_vm_access access) {
    auto &vm = *static_cast<FailingPlatformVm *>(context);
    return vm.platform->protect(vm.platform->context, address, bytes, access);
  }

  static nalloc_vm_status release(void *context, nalloc_vm_region region) {
    auto &vm = *static_cast<FailingPlatformVm *>(context);
    ++vm.release_calls;
    if (vm.release_calls == vm.failed_release_call) {
      return NALLOC_VM_SYSTEM_ERROR;
    }
    return vm.platform->release(vm.platform->context, region);
  }

  static nalloc_vm_status advise_huge(void *context, std::uintptr_t address,
                                      std::size_t bytes,
                                      nalloc_vm_huge_page_mode mode) {
    auto &vm = *static_cast<FailingPlatformVm *>(context);
    return vm.platform->advise_huge(vm.platform->context, address, bytes, mode);
  }

  nalloc_vm_backend backend() {
    return {this,    query,   reserve, commit,     decommit,
            discard, protect, release, advise_huge};
  }
};

class ProcessRuntimePlatform : public ::testing::Test {
protected:
  void SetUp() override {
    const nalloc_process_result result = nalloc_process_runtime_bootstrap(
        nalloc_vm_platform_backend(), NALLOC_GEOMETRY_G1, &runtime_);
    ready_ = result.outcome == NALLOC_PROCESS_BOOTSTRAP_PUBLISHED;
  }

  void TearDown() override {
    if (thread_.state == NALLOC_THREAD_REGISTERED) {
      EXPECT_EQ(nalloc_thread_close(&runtime_.small, &thread_).outcome,
                NALLOC_SMALL_OK);
    }
    if (runtime_.backend != nullptr) {
      EXPECT_EQ(nalloc_process_runtime_release(&runtime_), NALLOC_VM_OK);
    }
  }

  void require_runtime() {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap process runtime";
    }
  }

  nalloc_process_runtime runtime_{};
  nalloc_thread thread_{};
  bool ready_{false};
};

TEST_F(ProcessRuntimePlatform, ComposesAndReleasesEveryAllocationRegime) {
  require_runtime();
  ASSERT_TRUE(nalloc_process_runtime_is_published(&runtime_));
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_small_slab_density_policy policy = runtime_.density[value];
    EXPECT_TRUE(policy.allow_sparse_fallback);
    EXPECT_EQ(policy.reserved, 0U);
  }
  ASSERT_TRUE(nalloc_thread_initialize(&thread_));
  ASSERT_EQ(nalloc_thread_register(&runtime_.small, 0U, &thread_).outcome,
            NALLOC_SMALL_OK);

  constexpr std::array<std::size_t, 3> sizes{64U, std::size_t{64U} * 1024U,
                                             std::size_t{2U} * 1024U * 1024U};
  std::array<std::uintptr_t, sizes.size()> addresses{};
  for (std::size_t index = 0U; index < sizes.size(); ++index) {
    ASSERT_EQ(nalloc_allocation_allocate_registered(
                  &runtime_.allocation, &thread_, sizes[index],
                  NALLOC_SIZE_CLASS_MIN_ALIGNMENT, &addresses[index])
                  .outcome,
              NALLOC_DISPATCH_OK);
    nalloc_page_id page = nalloc_page_id_invalid();
    EXPECT_TRUE(nalloc_geometry_try_page_id(&runtime_.layout.geometry,
                                            addresses[index], &page));
  }
  for (const std::uintptr_t address : addresses) {
    EXPECT_EQ(
        nalloc_allocation_deallocate(&runtime_.allocation, &thread_, address)
            .outcome,
        NALLOC_DISPATCH_OK);
  }

  EXPECT_EQ(nalloc_thread_close(&runtime_.small, &thread_).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_process_runtime_release(&runtime_), NALLOC_VM_OK);
  EXPECT_EQ(runtime_.backend, nullptr);
  EXPECT_FALSE(nalloc_geometry_layout_has_reservations(&runtime_.layout));
}

TEST_F(ProcessRuntimePlatform, RejectsBootstrapOverPublishedRuntime) {
  require_runtime();
  EXPECT_EQ(nalloc_process_runtime_bootstrap(nalloc_vm_platform_backend(),
                                             NALLOC_GEOMETRY_G1, &runtime_)
                .outcome,
            NALLOC_PROCESS_BOOTSTRAP_INVALID);
  EXPECT_TRUE(nalloc_process_runtime_is_published(&runtime_));
}

TEST_F(ProcessRuntimePlatform,
       ReclamationStepResolvesPublishedNodeAndReclaimsSharedPages) {
  require_runtime();
  ASSERT_TRUE(nalloc_thread_initialize(&thread_));
  ASSERT_EQ(nalloc_thread_register(&runtime_.small, 0U, &thread_).outcome,
            NALLOC_SMALL_OK);

  constexpr std::size_t allocation_bytes = std::size_t{2U} * 1024U * 1024U;
  std::uintptr_t address = 0U;
  ASSERT_EQ(nalloc_allocation_allocate_registered(
                &runtime_.allocation, &thread_, allocation_bytes,
                NALLOC_SIZE_CLASS_MIN_ALIGNMENT, &address)
                .outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_EQ(
      nalloc_allocation_deallocate(&runtime_.allocation, &thread_, address)
          .outcome,
      NALLOC_DISPATCH_OK);
  ASSERT_EQ(nalloc_thread_close(&runtime_.small, &thread_).outcome,
            NALLOC_SMALL_OK);

  std::array<nalloc_owner_retention, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      observations{};
  std::array<nalloc_retention_policy, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      policies{};
  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(
      nalloc_extent_retention_cursor_initialize(&runtime_.page_slots, &cursor));
  const nalloc_node_reclamation_policy policy{
      0U,
      nalloc_retention_policy{0U, NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 1U,
                              NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U},
      nalloc_extent_retention_policy{NALLOC_EXTENT_RETENTION_PAGE_CAPACITY,
                                     UINT16_MAX, UINT8_MAX, 0U},
  };
  nalloc_node_reclamation_report report{};

  ASSERT_EQ(nalloc_process_reclamation_step(&runtime_, &policy,
                                            observations.data(),
                                            policies.data(), &cursor, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
  ASSERT_EQ(nalloc_process_reclamation_step(&runtime_, &policy,
                                            observations.data(),
                                            policies.data(), &cursor, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
  EXPECT_GE(report.shared_retained_pages, allocation_bytes / 4096U);
  EXPECT_GE(report.shared_reclamation.reclaimed_pages,
            allocation_bytes / 4096U);

  ASSERT_EQ(nalloc_process_reclamation_step(&runtime_, &policy,
                                            observations.data(),
                                            policies.data(), &cursor, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT);
  ASSERT_EQ(nalloc_process_reclamation_step(&runtime_, &policy,
                                            observations.data(),
                                            policies.data(), &cursor, &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_NONE);
  EXPECT_EQ(report.observed_retained_pages, 0U);
}

TEST_F(ProcessRuntimePlatform, InvalidReclamationScratchPreservesOutput) {
  require_runtime();
  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(
      nalloc_extent_retention_cursor_initialize(&runtime_.page_slots, &cursor));
  const nalloc_node_reclamation_policy policy{
      0U,
      nalloc_retention_policy{0U, NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 1U,
                              NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U},
      nalloc_extent_retention_policy{NALLOC_EXTENT_RETENTION_PAGE_CAPACITY,
                                     UINT16_MAX, UINT8_MAX, 0U},
  };
  nalloc_node_reclamation_report report{};
  report.generation = 73U;
  report.request_kind = NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM;

  EXPECT_EQ(nalloc_process_reclamation_step(&runtime_, &policy, nullptr,
                                            nullptr, &cursor, &report),
            NALLOC_NODE_MAINTENANCE_INVALID);
  EXPECT_EQ(report.generation, 73U);
  EXPECT_EQ(report.request_kind, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM);
}

TEST(ProcessRuntime, RollsBackNestedPoolsWhenExtentPoolReserveFails) {
  FailingPlatformVm vm;
  vm.failed_reserve_call = NALLOC_GEOMETRY_REGION_COUNT + 2U;
  const nalloc_vm_backend backend = vm.backend();
  nalloc_process_runtime runtime{};

  const nalloc_process_result result =
      nalloc_process_runtime_bootstrap(&backend, NALLOC_GEOMETRY_G1, &runtime);

  EXPECT_EQ(result.outcome, NALLOC_PROCESS_BOOTSTRAP_FAILED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(runtime.backend, nullptr);
  EXPECT_FALSE(nalloc_geometry_layout_has_reservations(&runtime.layout));
  EXPECT_FALSE(nalloc_node_pool_has_reservation(&runtime.node_pool));
  EXPECT_FALSE(nalloc_extent_pool_has_reservation(&runtime.extent_pool));
}

TEST(ProcessRuntime, AccountsExactG1BootstrapMetadataCommitment) {
  FailingPlatformVm vm;
  const nalloc_vm_backend backend = vm.backend();
  nalloc_process_runtime runtime{};

  const nalloc_process_result result =
      nalloc_process_runtime_bootstrap(&backend, NALLOC_GEOMETRY_G1, &runtime);

  ASSERT_EQ(result.outcome, NALLOC_PROCESS_BOOTSTRAP_PUBLISHED);
  EXPECT_EQ(vm.commit_calls, 68U);
  EXPECT_EQ(vm.committed_bytes, std::size_t{404U} * 1024U);
  EXPECT_EQ(nalloc_process_runtime_release(&runtime), NALLOC_VM_OK);
}

TEST(ProcessRuntime, RetainsExactCleanupHandleWhenRollbackReleaseFails) {
  FailingPlatformVm vm;
  vm.failed_reserve_call = NALLOC_GEOMETRY_REGION_COUNT + 2U;
  vm.failed_release_call = 1U;
  const nalloc_vm_backend backend = vm.backend();
  nalloc_process_runtime runtime{};

  const nalloc_process_result result =
      nalloc_process_runtime_bootstrap(&backend, NALLOC_GEOMETRY_G1, &runtime);

  ASSERT_EQ(result.outcome, NALLOC_PROCESS_BOOTSTRAP_CLEANUP_REQUIRED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_SYSTEM_ERROR);
  EXPECT_TRUE(nalloc_node_pool_has_reservation(&runtime.node_pool));
  EXPECT_FALSE(nalloc_geometry_layout_has_reservations(&runtime.layout));
  vm.failed_release_call = 0U;
  EXPECT_EQ(nalloc_process_runtime_release(&runtime), NALLOC_VM_OK);
  EXPECT_EQ(runtime.backend, nullptr);
}

} // namespace
