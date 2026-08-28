#include <array>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/large_runtime.h"

namespace {

class LargeRunRuntimePlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_large_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
      return;
    }
    runtime_ = {&layout_, &pool_, backend_};
    ready_ = nalloc_large_run_active_initialize(&active_) &&
             nalloc_large_runtime_is_canonical(&runtime_);
  }

  void TearDown() override {
    if (ready_) {
      bool has_live = false;
      const nalloc_large_result reconciled = nalloc_large_run_reconcile_owner(
          &runtime_, owner_, &active_, &has_live);
      EXPECT_EQ(reconciled.outcome, NALLOC_LARGE_OK);
      EXPECT_FALSE(has_live);
    }
    if (nalloc_large_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_large_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_runtime() {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap large run runtime";
    }
  }

  std::uintptr_t allocate(std::uint32_t pages, std::size_t alignment = 4096U) {
    const std::size_t size =
        static_cast<std::size_t>(pages) * layout_.page_size - 1U;
    std::uintptr_t address = 0U;
    if (!nalloc_large_run_allocate_prepared_unchecked(
            &runtime_, &active_, pages, size, alignment, &address)) {
      EXPECT_EQ(nalloc_large_run_allocate_transition(&runtime_, owner_,
                                                     &active_, pages, size,
                                                     alignment, &address)
                    .outcome,
                NALLOC_LARGE_OK);
    }
    return address;
  }

  nalloc_page_descriptor descriptor(std::uintptr_t address) const {
    const nalloc_page_id page =
        nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
    const std::uintptr_t record =
        nalloc_geometry_descriptor_unchecked(&layout_.geometry, page);
    // Test deliberately reads separately mapped descriptor metadata.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return *reinterpret_cast<const nalloc_page_descriptor *>(record);
  }

  nalloc_page_descriptor *descriptor_record(std::uintptr_t address) const {
    const nalloc_page_id page =
        nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
    return nalloc_prepared_run_descriptor_record_unchecked(&layout_, page);
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_large_pool pool_{};
  nalloc_large_runtime runtime_{};
  nalloc_large_run_active active_{};
  nalloc_owner_token owner_{nalloc_owner_token_make(1U)};
  bool ready_{};
};

TEST(LargeRunRuntime, FreezesCompactExternalState) {
  EXPECT_EQ(sizeof(nalloc_large_result), 2U);
  EXPECT_EQ(sizeof(nalloc_large_runtime), sizeof(void *) * 3U);
  EXPECT_EQ(sizeof(nalloc_large_run_active), 20U);
  EXPECT_EQ(sizeof(nalloc_large_container_policy), 64U);
  EXPECT_EQ(alignof(nalloc_large_container_policy), 64U);
  EXPECT_FALSE(nalloc_large_runtime_is_canonical(nullptr));
  EXPECT_FALSE(nalloc_large_run_active_initialize(nullptr));

  nalloc_large_run_active active{};
  ASSERT_TRUE(nalloc_large_run_active_initialize(&active));
  EXPECT_TRUE(nalloc_active_ref_is_exhausted(active.container));
  EXPECT_TRUE(nalloc_active_ref_is_exhausted(active.candidate_head));
  EXPECT_EQ(active.run.remaining_pages, 0U);
  EXPECT_EQ(active.live_count, 0U);
}

TEST_F(LargeRunRuntimePlatform,
       PreparedContainerConsumesDifferentExactRunsWithoutReclassification) {
  require_runtime();
  constexpr std::array<std::uint32_t, 4U> pages{257U, 300U, 512U, 700U};
  std::array<std::uintptr_t, pages.size()> addresses{};
  for (std::size_t index = 0U; index < pages.size(); ++index) {
    addresses[index] = allocate(pages[index]);
    const nalloc_page_descriptor observed = descriptor(addresses[index]);
    EXPECT_EQ(nalloc_page_descriptor_kind(observed),
              NALLOC_PAGE_KIND_PREPARED_RUN);
    EXPECT_EQ(nalloc_page_descriptor_prepared_run_page_count(observed),
              pages[index]);
    if (index != 0U) {
      EXPECT_EQ(addresses[index] - addresses[index - 1U],
                static_cast<std::size_t>(pages[index - 1U]) *
                    layout_.page_size);
    }
  }
  EXPECT_EQ(active_.live_count, pages.size());

  for (const std::uintptr_t address : addresses) {
    EXPECT_EQ(
        nalloc_large_run_deallocate_checked(&runtime_, owner_, address).outcome,
        NALLOC_LARGE_OK);
  }
}

TEST_F(LargeRunRuntimePlatform, RemoteReturnAndDrainAvoidPayloadAccess) {
  require_runtime();
  constexpr std::uint32_t pages = NALLOC_CHUNK_PAGES;
  constexpr std::size_t allocation_count = 8U;
  std::array<std::uintptr_t, allocation_count> addresses{};
  for (std::uintptr_t &address : addresses) {
    address = allocate(pages);
  }
  const std::size_t bytes = static_cast<std::size_t>(pages) * layout_.page_size;
  ASSERT_EQ(
      nalloc_vm_protect(backend_, addresses[0], bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);
  for (const std::uintptr_t address : addresses) {
    ASSERT_EQ(nalloc_large_run_deallocate_checked(
                  &runtime_, nalloc_owner_token_make(2U), address)
                  .outcome,
              NALLOC_LARGE_OK);
  }
  EXPECT_EQ(allocate(pages), addresses[0]);
  ASSERT_EQ(nalloc_vm_protect(backend_, addresses[0], bytes,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(nalloc_large_run_deallocate_checked(&runtime_, owner_, addresses[0])
                .outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRunRuntimePlatform,
       ReconciliationKeepsLiveContainerThenRetiresItAfterReturn) {
  require_runtime();
  const std::uintptr_t first = allocate(257U);
  const std::uintptr_t second = allocate(300U);
  ASSERT_EQ(
      nalloc_large_run_deallocate_checked(&runtime_, owner_, first).outcome,
      NALLOC_LARGE_OK);

  bool has_live = false;
  ASSERT_EQ(
      nalloc_large_run_reconcile_owner(&runtime_, owner_, &active_, &has_live)
          .outcome,
      NALLOC_LARGE_OK);
  EXPECT_TRUE(has_live);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(second)),
            NALLOC_PAGE_KIND_PREPARED_RUN);

  ASSERT_EQ(
      nalloc_large_run_deallocate_checked(&runtime_, owner_, second).outcome,
      NALLOC_LARGE_OK);
  ASSERT_EQ(
      nalloc_large_run_reconcile_owner(&runtime_, owner_, &active_, &has_live)
          .outcome,
      NALLOC_LARGE_OK);
  EXPECT_FALSE(has_live);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(second)),
            NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(LargeRunRuntimePlatform,
       CheckedBoundaryRejectsInteriorAndDuplicateReturns) {
  require_runtime();
  const std::uintptr_t address = allocate(300U);
  EXPECT_EQ(nalloc_large_run_deallocate_checked(&runtime_, owner_,
                                                address + layout_.page_size)
                .outcome,
            NALLOC_LARGE_INVALID);
  EXPECT_EQ(
      nalloc_large_run_deallocate_checked(&runtime_, owner_, address).outcome,
      NALLOC_LARGE_OK);
  EXPECT_EQ(
      nalloc_large_run_deallocate_checked(&runtime_, owner_, address).outcome,
      NALLOC_LARGE_INVALID);
}

TEST_F(LargeRunRuntimePlatform,
       RolloverRejectsCorruptReturnedStartAfterPreparedMapping) {
  require_runtime();
  const std::uintptr_t address = allocate(257U);
  ASSERT_EQ(
      nalloc_large_run_deallocate_checked(&runtime_, owner_, address).outcome,
      NALLOC_LARGE_OK);
  *descriptor_record(address) = nalloc_page_descriptor_unused();

  bool has_live = false;
  EXPECT_EQ(
      nalloc_large_run_reconcile_owner(&runtime_, owner_, &active_, &has_live)
          .outcome,
      NALLOC_LARGE_QUARANTINED);
  ready_ = false;
}

TEST_F(LargeRunRuntimePlatform, PreparedCursorHonorsOverAlignment) {
  require_runtime();
  constexpr std::size_t alignment = std::size_t{4U} * 1024U * 1024U;
  const std::uintptr_t first = allocate(257U);
  const std::uintptr_t aligned = allocate(300U, alignment);
  EXPECT_EQ(aligned % alignment, 0U);
  EXPECT_GT(aligned, first);
  EXPECT_EQ(
      nalloc_large_run_deallocate_checked(&runtime_, owner_, first).outcome,
      NALLOC_LARGE_OK);
  EXPECT_EQ(
      nalloc_large_run_deallocate_checked(&runtime_, owner_, aligned).outcome,
      NALLOC_LARGE_OK);
}

} // namespace
