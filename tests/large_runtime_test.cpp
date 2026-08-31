#include <array>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/large_plane.h"
#include "nalloc/internal/large_runtime.h"
#include "tests/large_reclaim_vm.h"

namespace {

using nalloc_test::large_reclaim_backend;
using nalloc_test::LargeReclaimVm;

class LargeRuntimePlatform : public ::testing::Test {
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
    ready_ = nalloc_large_active_initialize(&active_) &&
             nalloc_large_runtime_is_canonical(&runtime_);
  }

  void TearDown() override {
    if (ready_) {
      bool has_live = false;
      const nalloc_large_result reconciled =
          nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live);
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

  std::uintptr_t allocate_with_target(std::uint32_t pages,
                                      std::size_t target_bytes,
                                      std::size_t alignment = 4096U) {
    const std::size_t size =
        static_cast<std::size_t>(pages) * layout_.page_size - 1U;
    std::uintptr_t address = 0U;
    if (!nalloc_large_allocate_active(&runtime_, &active_, pages, size,
                                      alignment, &address)) {
      EXPECT_EQ(nalloc_large_allocate_transition(
                    &runtime_, owner_, &active_, target_bytes,
                    NALLOC_LARGE_BACKING_PREFER_HUGE, pages, size, alignment,
                    &address)
                    .outcome,
                NALLOC_LARGE_OK);
    }
    return address;
  }

  std::uintptr_t allocate(std::uint32_t pages, std::size_t alignment = 4096U) {
    return allocate_with_target(pages, NALLOC_LARGE_CONTAINER_MIN_BYTES,
                                alignment);
  }

  nalloc_page_descriptor descriptor(std::uintptr_t address) const {
    const nalloc_page_id page =
        nalloc_geometry_page_id(&layout_.geometry, address);
    const std::uintptr_t record =
        nalloc_geometry_descriptor(&layout_.geometry, page);
    // Test deliberately reads separately mapped descriptor metadata.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return *reinterpret_cast<const nalloc_page_descriptor *>(record);
  }

  nalloc_page_descriptor *descriptor_record(std::uintptr_t address) const {
    const nalloc_page_id page =
        nalloc_geometry_page_id(&layout_.geometry, address);
    return nalloc_slot_range_descriptor_record(&layout_, page);
  }

  nalloc_large_container_policy *
  container_policy(nalloc_page_id container) const {
    const std::uintptr_t address =
        layout_.bases[NALLOC_GEOMETRY_REGION_LOCAL] +
        static_cast<std::uintptr_t>(container.value + 2U) *
            NALLOC_GEOMETRY_LOCAL_RECORD_BYTES;
    // Test deliberately reads separately mapped owner-local metadata.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return reinterpret_cast<nalloc_large_container_policy *>(address);
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_large_pool pool_{};
  nalloc_large_runtime runtime_{};
  nalloc_large_active active_{};
  nalloc_owner_token owner_{nalloc_owner_token_make(1U)};
  bool ready_{};
};

TEST(LargeRuntime, FreezesCompactExternalState) {
  EXPECT_EQ(sizeof(nalloc_large_result), 2U);
  EXPECT_EQ(sizeof(nalloc_large_runtime), sizeof(void *) * 3U);
  EXPECT_EQ(sizeof(nalloc_large_active), 24U);
  EXPECT_EQ(sizeof(nalloc_large_container_policy), 64U);
  EXPECT_EQ(alignof(nalloc_large_container_policy), 64U);
  EXPECT_EQ(offsetof(nalloc_large_container_policy, free_ranges), 16U);
  EXPECT_EQ(NALLOC_LARGE_FREE_RANGE_CAPACITY, 6U);
  EXPECT_EQ(NALLOC_LARGE_CONTAINER_CHAIN_CAPACITY, 386560U);
  EXPECT_FALSE(nalloc_large_runtime_is_canonical(nullptr));
  EXPECT_FALSE(nalloc_large_active_initialize(nullptr));

  nalloc_large_active active{};
  ASSERT_TRUE(nalloc_large_active_initialize(&active));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active.container));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active.candidate_head));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active.candidate_tail));
  EXPECT_EQ(active.cursor.available_slots, 0U);
  EXPECT_EQ(active.live_count, 0U);
}

TEST_F(LargeRuntimePlatform,
       ActiveSlabConsumesDifferentSlotRangesWithoutReclassification) {
  require_runtime();
  constexpr std::array<std::uint32_t, 4U> pages{257U, 300U, 512U, 700U};
  std::array<std::uintptr_t, pages.size()> addresses{};
  for (std::size_t index = 0U; index < pages.size(); ++index) {
    addresses[index] = allocate(pages[index]);
    const nalloc_page_descriptor observed = descriptor(addresses[index]);
    EXPECT_EQ(nalloc_page_descriptor_kind(observed),
              NALLOC_PAGE_KIND_SLOT_RANGE);
    EXPECT_EQ(nalloc_page_descriptor_slot_range_slot_count(observed),
              pages[index]);
    if (index != 0U) {
      EXPECT_EQ(addresses[index] - addresses[index - 1U],
                static_cast<std::size_t>(pages[index - 1U]) *
                    layout_.page_size);
    }
  }
  EXPECT_EQ(active_.live_count, pages.size());

  for (const std::uintptr_t address : addresses) {
    EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
              NALLOC_LARGE_OK);
  }
}

TEST_F(LargeRuntimePlatform, HugeAdviceIsControlledByTheColdTransition) {
  require_runtime();
  if ((layout_.vm_capabilities &
       (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) !=
      (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) {
    GTEST_SKIP() << "platform has no huge-page advice";
  }

  LargeReclaimVm vm{backend_};
  const nalloc_vm_backend wrapped = large_reclaim_backend(vm);
  const nalloc_large_runtime runtime{&layout_, &pool_, &wrapped};
  constexpr std::uint32_t pages = 32U;
  const std::size_t size =
      static_cast<std::size_t>(pages) * NALLOC_LARGE_ZONE_PAGE_BYTES;
  std::uintptr_t address = 0U;
  ASSERT_EQ(nalloc_large_allocate_transition(
                &runtime, owner_, &active_, NALLOC_MEDIUM_CONTAINER_MIN_BYTES,
                NALLOC_LARGE_BACKING_DEFAULT, pages, size, layout_.page_size,
                &address)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(vm.huge_advice_calls, 0U);

  ASSERT_EQ(nalloc_large_try_deallocate(&runtime, owner_, address).outcome,
            NALLOC_LARGE_OK);
  bool has_live = true;
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  ASSERT_FALSE(has_live);

  ASSERT_EQ(nalloc_large_allocate_transition(
                &runtime, owner_, &active_, NALLOC_MEDIUM_CONTAINER_MIN_BYTES,
                NALLOC_LARGE_BACKING_PREFER_HUGE, pages, size,
                layout_.page_size, &address)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(vm.huge_advice_calls, 1U);
  EXPECT_EQ(vm.huge_advice_bytes, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  EXPECT_EQ(vm.huge_advice_mode, NALLOC_VM_HUGE_PAGE_PREFER);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime, owner_, address).outcome,
            NALLOC_LARGE_OK);
  has_live = true;
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  ASSERT_FALSE(has_live);

  ASSERT_EQ(nalloc_large_allocate_transition(
                &runtime, owner_, &active_, NALLOC_MEDIUM_CONTAINER_MIN_BYTES,
                NALLOC_LARGE_BACKING_AVOID_HUGE, pages, size, layout_.page_size,
                &address)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(vm.huge_advice_calls, 2U);
  EXPECT_EQ(vm.huge_advice_bytes, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  EXPECT_EQ(vm.huge_advice_mode, NALLOC_VM_HUGE_PAGE_AVOID);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime, owner_, address).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform, HugeAdviceFailureIsBestEffort) {
  require_runtime();
  if ((layout_.vm_capabilities &
       (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) !=
      (NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE)) {
    GTEST_SKIP() << "platform has no huge-page advice";
  }

  LargeReclaimVm vm{backend_};
  vm.huge_advice_status = NALLOC_VM_SYSTEM_ERROR;
  const nalloc_vm_backend wrapped = large_reclaim_backend(vm);
  const nalloc_large_runtime runtime{&layout_, &pool_, &wrapped};
  constexpr std::uint32_t pages = 32U;
  const std::size_t size =
      static_cast<std::size_t>(pages) * NALLOC_LARGE_ZONE_PAGE_BYTES;
  std::uintptr_t address = 0U;
  EXPECT_EQ(nalloc_large_allocate_transition(
                &runtime, owner_, &active_, NALLOC_MEDIUM_CONTAINER_MIN_BYTES,
                NALLOC_LARGE_BACKING_PREFER_HUGE, pages, size,
                layout_.page_size, &address)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(vm.huge_advice_calls, 1U);
  EXPECT_NE(address, 0U);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime, owner_, address).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform,
       InvalidBackingPolicyDoesNotMutateTheContainerState) {
  require_runtime();
  const nalloc_large_active before = active_;
  std::uintptr_t address = 17U;
  EXPECT_EQ(nalloc_large_allocate_transition(
                &runtime_, owner_, &active_, NALLOC_MEDIUM_CONTAINER_MIN_BYTES,
                NALLOC_LARGE_BACKING_AVOID_HUGE + UINT8_C(1), 32U,
                static_cast<std::size_t>(32U) * layout_.page_size,
                layout_.page_size, &address)
                .outcome,
            NALLOC_LARGE_INVALID);
  EXPECT_EQ(address, 17U);
  EXPECT_EQ(active_.cursor.next_slot.value, before.cursor.next_slot.value);
  EXPECT_EQ(active_.cursor.available_slots, before.cursor.available_slots);
  EXPECT_EQ(active_.container.value, before.container.value);
  EXPECT_EQ(active_.candidate_head.value, before.candidate_head.value);
  EXPECT_EQ(active_.candidate_tail.value, before.candidate_tail.value);
  EXPECT_EQ(active_.live_count, before.live_count);
}

TEST_F(LargeRuntimePlatform,
       BoundedCandidateSearchAdvancesPastAnUnsuitablePrefix) {
  require_runtime();
  constexpr std::uint32_t pages = 64U;
  constexpr std::size_t target_bytes = std::size_t{256U} * 1024U;
  constexpr std::size_t initial_count = 7U;
  constexpr std::size_t attempt_count = 16U;
  std::array<std::uintptr_t, initial_count + attempt_count> addresses{};
  std::size_t count = 0U;
  for (; count < initial_count; ++count) {
    addresses[count] = allocate_with_target(pages, target_bytes);
    ASSERT_NE(addresses[count], 0U);
  }

  const std::uintptr_t returned = addresses[0];
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, returned).outcome,
            NALLOC_LARGE_OK);
  bool reused = false;
  for (std::size_t attempt = 0U; attempt < attempt_count; ++attempt) {
    addresses[count] = allocate_with_target(pages, target_bytes);
    ASSERT_NE(addresses[count], 0U);
    reused = reused || addresses[count] == returned;
    ++count;
    if (reused) {
      break;
    }
  }
  EXPECT_TRUE(reused);

  for (std::size_t index = 1U; index < count; ++index) {
    EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, addresses[index])
                  .outcome,
              NALLOC_LARGE_OK);
  }
}

TEST_F(LargeRuntimePlatform, WideFifoBatchReusesFirstRoundContainers) {
  require_runtime();
  constexpr std::uint32_t pages = 32U;
  constexpr std::size_t allocation_count = 128U;
  constexpr std::size_t repeated_rounds = 3U;
  std::array<nalloc_chunk_id, allocation_count> first_round_chunks{};
  std::array<std::uintptr_t, allocation_count> addresses{};

  for (std::size_t index = 0U; index < allocation_count; ++index) {
    std::uintptr_t &address = addresses[index];
    address = allocate_with_target(pages, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
    ASSERT_NE(address, 0U);
    first_round_chunks[index] = nalloc_geometry_chunk_id(
        nalloc_geometry_page_id(&layout_.geometry, address));
  }
  for (const std::uintptr_t address : addresses) {
    ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
              NALLOC_LARGE_OK);
  }

  for (std::size_t round = 0U; round < repeated_rounds; ++round) {
    std::size_t outside_first_round = 0U;
    for (std::uintptr_t &address : addresses) {
      address = allocate_with_target(pages, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
      ASSERT_NE(address, 0U);
      const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(
          nalloc_geometry_page_id(&layout_.geometry, address));
      bool seen = false;
      for (const nalloc_chunk_id prior : first_round_chunks) {
        seen = seen || chunk.value == prior.value;
      }
      outside_first_round += seen ? 0U : 1U;
    }
    EXPECT_EQ(outside_first_round, 0U) << "round " << round;
    for (const std::uintptr_t address : addresses) {
      ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
                NALLOC_LARGE_OK);
    }
  }
}

TEST_F(LargeRuntimePlatform,
       OwnerEmptyReclaimPassDecommitsProtectedCurrentContainer) {
  require_runtime();
  constexpr std::uint32_t pages = 32U;
  const std::uintptr_t address =
      allocate_with_target(pages, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_vm_protect(
                backend_,
                nalloc_geometry_page_address(&layout_.geometry, container),
                NALLOC_MEDIUM_CONTAINER_MIN_BYTES, NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  std::uint32_t reclaimed_pages = 17U;
  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, NALLOC_LARGE_CANDIDATE_SCAN_BUDGET,
                4096U, false, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, NALLOC_CHUNK_PAGES);
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.container));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.candidate_head));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.candidate_tail));
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(address)),
            NALLOC_PAGE_KIND_UNUSED);
}

TEST_F(LargeRuntimePlatform,
       OwnerEmptyReclaimPassPreservesLiveContainerWithoutPayloadAccess) {
  require_runtime();
  constexpr std::uint32_t pages = 32U;
  const std::uintptr_t returned =
      allocate_with_target(pages, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  const std::uintptr_t live =
      allocate_with_target(pages, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, returned).outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, returned,
                        static_cast<std::size_t>(pages) * layout_.page_size,
                        NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  std::uint32_t reclaimed_pages = 17U;
  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, NALLOC_LARGE_CANDIDATE_SCAN_BUDGET,
                4096U, false, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, 0U);
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.container));
  ASSERT_FALSE(nalloc_slab_ref_is_exhausted(active_.candidate_head));
  EXPECT_EQ(container_policy(container)->live_count, 1U);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(live)),
            NALLOC_PAGE_KIND_SLOT_RANGE);

  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, live).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, NALLOC_LARGE_CANDIDATE_SCAN_BUDGET,
                4096U, false, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, NALLOC_CHUNK_PAGES);
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.candidate_head));
}

TEST_F(LargeRuntimePlatform, OwnerEmptyReclaimPassHonorsTheContainerLimit) {
  require_runtime();
  constexpr std::uint32_t pages = NALLOC_CHUNK_PAGES;
  const std::uintptr_t first =
      allocate_with_target(pages, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  const std::uintptr_t second =
      allocate_with_target(pages, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, first).outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, second).outcome,
            NALLOC_LARGE_OK);

  std::uint32_t reclaimed_pages = 0U;
  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, 1U, 4096U, false, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, NALLOC_CHUNK_PAGES);
  EXPECT_FALSE(nalloc_slab_ref_is_exhausted(active_.candidate_head));

  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, 1U, 4096U, false, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, NALLOC_CHUNK_PAGES);
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.candidate_head));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.candidate_tail));
}

TEST_F(LargeRuntimePlatform, OwnerEmptyReclaimPassPrefersSparseReuseContainer) {
  require_runtime();
  constexpr std::uint32_t pages = 32U;
  constexpr std::size_t size =
      static_cast<std::size_t>(pages) * NALLOC_LARGE_ZONE_PAGE_BYTES - 1U;
  std::uintptr_t first = 0U;
  ASSERT_EQ(nalloc_large_allocate_transition(
                &runtime_, owner_, &active_, NALLOC_MEDIUM_CONTAINER_MIN_BYTES,
                NALLOC_LARGE_BACKING_DEFAULT, pages, size, layout_.page_size,
                &first)
                .outcome,
            NALLOC_LARGE_OK);
  const std::uintptr_t second = allocate_with_target(
      NALLOC_CHUNK_PAGES, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, first).outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, second).outcome,
            NALLOC_LARGE_OK);

  std::uint32_t reclaimed_pages = 0U;
  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, NALLOC_LARGE_CANDIDATE_SCAN_BUDGET,
                4096U, true, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(first)),
            NALLOC_PAGE_KIND_RETAINED);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(second)),
            NALLOC_PAGE_KIND_UNUSED);
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.container));
  ASSERT_FALSE(nalloc_slab_ref_is_exhausted(active_.candidate_head));
  EXPECT_EQ(active_.candidate_head.value, active_.candidate_tail.value);
  EXPECT_EQ(container_policy(nalloc_slab_ref_page(active_.candidate_head))
                ->live_count,
            0U);

  reclaimed_pages = 17U;
  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, NALLOC_LARGE_CANDIDATE_SCAN_BUDGET,
                4096U, true, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, 0U);
  EXPECT_EQ(active_.candidate_head.value, active_.candidate_tail.value);
}

TEST_F(LargeRuntimePlatform,
       OwnerEmptyReclaimPassSkipsContainersAboveThePageBudget) {
  require_runtime();
  constexpr std::uint32_t pages = 4097U;
  const std::uintptr_t address =
      allocate_with_target(pages, NALLOC_LARGE_CONTAINER_MIN_BYTES);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);

  std::uint32_t reclaimed_pages = 17U;
  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, NALLOC_LARGE_CANDIDATE_SCAN_BUDGET,
                4096U, false, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, 0U);
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(active_.container));
  EXPECT_FALSE(nalloc_slab_ref_is_exhausted(active_.candidate_head));
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(address)),
            NALLOC_PAGE_KIND_SLOT_RANGE);
}

TEST_F(LargeRuntimePlatform,
       OwnerEmptyReclaimPassRejectsInvalidLimitsWithoutMutation) {
  require_runtime();
  const std::uintptr_t address =
      allocate_with_target(32U, NALLOC_MEDIUM_CONTAINER_MIN_BYTES);
  const nalloc_large_active before = active_;
  std::uint32_t reclaimed_pages = 17U;
  EXPECT_EQ(nalloc_large_reclaim_owner_empty_containers(
                &runtime_, owner_, &active_, 0U, 4096U, false, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_INVALID);
  EXPECT_EQ(reclaimed_pages, 17U);
  EXPECT_EQ(active_.cursor.next_slot.value, before.cursor.next_slot.value);
  EXPECT_EQ(active_.cursor.available_slots, before.cursor.available_slots);
  EXPECT_EQ(active_.container.value, before.container.value);
  EXPECT_EQ(active_.candidate_head.value, before.candidate_head.value);
  EXPECT_EQ(active_.candidate_tail.value, before.candidate_tail.value);
  EXPECT_EQ(active_.live_count, before.live_count);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform, ActiveCanonicalRejectsCorruptFreeRangeCache) {
  require_runtime();
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  const std::uintptr_t address = allocate_with_target(64U, target_bytes);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  nalloc_large_container_policy *const policy = container_policy(container);
  const nalloc_large_container_policy saved = *policy;
  ASSERT_TRUE(nalloc_large_active_is_canonical(&runtime_, owner_, &active_));

  policy->free_range_count = NALLOC_LARGE_FREE_RANGE_CAPACITY + 1U;
  EXPECT_FALSE(nalloc_large_active_is_canonical(&runtime_, owner_, &active_));
  *policy = saved;

  policy->free_range_count = 2U;
  policy->free_ranges[0] = {container, 2U};
  policy->free_ranges[1] = {nalloc_page_id_make(container.value + 1U), 2U};
  EXPECT_FALSE(nalloc_large_active_is_canonical(&runtime_, owner_, &active_));
  *policy = saved;

  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform,
       DeactivationRejectsNonterminalQueueTailWithoutMutation) {
  require_runtime();
  constexpr std::uint32_t pages = 64U;
  constexpr std::size_t target_bytes = std::size_t{256U} * 1024U;
  const std::uintptr_t first = allocate_with_target(pages, target_bytes);
  const std::uintptr_t second = allocate_with_target(pages, target_bytes);
  ASSERT_NE(first, 0U);
  ASSERT_NE(second, 0U);
  ASSERT_FALSE(nalloc_slab_ref_is_exhausted(active_.candidate_tail));

  nalloc_large_container_policy *const tail =
      container_policy(nalloc_slab_ref_page(active_.candidate_tail));
  tail->next_candidate = active_.candidate_tail;
  const nalloc_large_active before = active_;
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  const nalloc_large_container_policy current_before =
      *container_policy(container);
  std::uintptr_t address = 0U;
  const std::size_t size =
      static_cast<std::size_t>(pages) * layout_.page_size - 1U;
  EXPECT_EQ(nalloc_large_allocate_transition(
                &runtime_, owner_, &active_, target_bytes,
                NALLOC_LARGE_BACKING_PREFER_HUGE, pages, size,
                layout_.page_size, &address)
                .outcome,
            NALLOC_LARGE_QUARANTINED);
  EXPECT_EQ(address, 0U);
  EXPECT_EQ(active_.cursor.next_slot.value, before.cursor.next_slot.value);
  EXPECT_EQ(active_.cursor.available_slots, before.cursor.available_slots);
  EXPECT_EQ(active_.container.value, before.container.value);
  EXPECT_EQ(active_.candidate_head.value, before.candidate_head.value);
  EXPECT_EQ(active_.candidate_tail.value, before.candidate_tail.value);
  EXPECT_EQ(active_.live_count, before.live_count);
  EXPECT_EQ(container_policy(container)->free_range_count,
            current_before.free_range_count);
  EXPECT_EQ(container_policy(container)->linked, current_before.linked);

  tail->next_candidate = nalloc_slab_ref_exhausted();
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, first).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, second).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform,
       OverlappingReturnedRangeCannotPartiallyMutateCache) {
  require_runtime();
  constexpr std::uint32_t container_pages = 256U;
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  const std::uintptr_t first_live =
      allocate_with_target(container_pages, target_bytes);
  ASSERT_NE(first_live, 0U);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  const std::uintptr_t second_live = allocate_with_target(1U, target_bytes);
  ASSERT_NE(second_live, 0U);

  nalloc_large_container_policy *const policy = container_policy(container);
  ASSERT_EQ(policy->linked, 1U);
  policy->free_range_count = 2U;
  policy->free_range_overflow = 0U;
  policy->free_ranges[0] = {container, 10U};
  policy->free_ranges[1] = {nalloc_page_id_make(container.value + 12U), 8U};

  const nalloc_page_id corrupt = nalloc_page_id_make(container.value + 10U);
  nalloc_slot_range_descriptor_publish(
      &layout_, corrupt, 3U,
      static_cast<std::size_t>(3U) * layout_.page_size - 1U);
  const nalloc_page_id control = nalloc_page_id_make(
      (nalloc_geometry_chunk_id(corrupt).value << NALLOC_CHUNK_PAGE_SHIFT) +
      1U);
  nalloc_slab_return_local(
      nalloc_slab_local_record(&layout_, control),
      static_cast<std::uint16_t>(nalloc_geometry_page_in_chunk(corrupt).value));

  std::uintptr_t address = 0U;
  const std::size_t size =
      static_cast<std::size_t>(container_pages) * layout_.page_size - 1U;
  EXPECT_EQ(nalloc_large_allocate_transition(
                &runtime_, owner_, &active_, target_bytes,
                NALLOC_LARGE_BACKING_PREFER_HUGE, container_pages, size,
                layout_.page_size, &address)
                .outcome,
            NALLOC_LARGE_QUARANTINED);
  EXPECT_EQ(policy->free_range_count, 2U);
  EXPECT_EQ(policy->free_ranges[0].next_slot.value, container.value);
  EXPECT_EQ(policy->free_ranges[0].available_slots, 10U);
  EXPECT_EQ(policy->free_ranges[1].next_slot.value, container.value + 12U);
  EXPECT_EQ(policy->free_ranges[1].available_slots, 8U);
  ready_ = false;
}

TEST_F(LargeRuntimePlatform, NonLifoHoleIsReusedBeforeAnotherContainer) {
  require_runtime();
  constexpr std::uint32_t pages = 64U;
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  std::array<std::uintptr_t, 4U> addresses{};
  for (std::uintptr_t &address : addresses) {
    address = allocate_with_target(pages, target_bytes);
  }

  ASSERT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[1]).outcome,
      NALLOC_LARGE_OK);
  const std::uintptr_t reused = allocate_with_target(pages, target_bytes);
  EXPECT_EQ(reused, addresses[1]);

  EXPECT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[0]).outcome,
      NALLOC_LARGE_OK);
  EXPECT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[2]).outcome,
      NALLOC_LARGE_OK);
  EXPECT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[3]).outcome,
      NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, reused).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform, AdjacentReturnedRangesCoalesceForLargerRequest) {
  require_runtime();
  constexpr std::uint32_t pages = 64U;
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  std::array<std::uintptr_t, 4U> addresses{};
  for (std::uintptr_t &address : addresses) {
    address = allocate_with_target(pages, target_bytes);
  }

  ASSERT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[0]).outcome,
      NALLOC_LARGE_OK);
  ASSERT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[1]).outcome,
      NALLOC_LARGE_OK);
  const std::uintptr_t reused = allocate_with_target(2U * pages, target_bytes);
  EXPECT_EQ(reused, addresses[0]);

  EXPECT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[2]).outcome,
      NALLOC_LARGE_OK);
  EXPECT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[3]).outcome,
      NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, reused).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform, ReturnedRangeSelectionUsesBestFit) {
  require_runtime();
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  const std::uintptr_t best = allocate_with_target(48U, target_bytes);
  const std::uintptr_t first_live = allocate_with_target(32U, target_bytes);
  const std::uintptr_t larger = allocate_with_target(64U, target_bytes);
  const std::uintptr_t second_live = allocate_with_target(112U, target_bytes);

  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, best).outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, larger).outcome,
            NALLOC_LARGE_OK);
  const std::uintptr_t reused = allocate_with_target(40U, target_bytes);
  EXPECT_EQ(reused, best);

  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, first_live).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, second_live).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, reused).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform,
       BoundedReturnedRangeCacheReportsOverflowWithoutGrowingMetadata) {
  require_runtime();
  constexpr std::uint32_t pages = 16U;
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  std::array<std::uintptr_t, 16U> addresses{};
  for (std::uintptr_t &address : addresses) {
    address = allocate_with_target(pages, target_bytes);
  }
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  for (std::size_t index = 0U; index < 14U; index += 2U) {
    ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, addresses[index])
                  .outcome,
              NALLOC_LARGE_OK);
  }

  const std::uintptr_t next = allocate_with_target(17U, target_bytes);
  ASSERT_NE(next, 0U);
  const nalloc_large_container_policy *const policy =
      container_policy(container);
  EXPECT_EQ(policy->free_range_count, NALLOC_LARGE_FREE_RANGE_CAPACITY);
  EXPECT_EQ(policy->free_range_overflow, 1U);

  for (std::size_t index = 1U; index < addresses.size(); ++index) {
    if (index >= 14U || (index & 1U) != 0U) {
      EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, addresses[index])
                    .outcome,
                NALLOC_LARGE_OK);
    }
  }
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, next).outcome,
            NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform,
       ReturnedRangeSelectionMatchesDeterministicBoundedModel) {
  require_runtime();
  struct ModelRange {
    std::uint32_t first;
    std::uint32_t count;
  };
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  constexpr std::uint32_t container_pages = 256U;
  constexpr std::size_t scenario_count = 64U;
  std::uint32_t random = 0x9e3779b9U;
  auto next_random = [&random]() {
    random = random * 1664525U + 1013904223U;
    return random;
  };

  for (std::size_t scenario = 0U; scenario < scenario_count; ++scenario) {
    std::array<std::uintptr_t, container_pages> addresses{};
    std::array<std::uint32_t, container_pages> offsets{};
    std::array<std::uint32_t, container_pages> counts{};
    std::array<bool, container_pages> returned{};
    std::size_t allocation_count = 0U;
    std::uint32_t offset = 0U;
    while (offset < container_pages) {
      const std::uint32_t remaining = container_pages - offset;
      const std::uint32_t limit = remaining < 31U ? remaining : 31U;
      const std::uint32_t count = 1U + next_random() % limit;
      offsets[allocation_count] = offset;
      counts[allocation_count] = count;
      addresses[allocation_count] = allocate_with_target(count, target_bytes);
      offset += count;
      ++allocation_count;
    }
    ASSERT_GE(allocation_count, 2U);

    std::size_t returned_count = 0U;
    for (std::size_t index = 0U; index < allocation_count; ++index) {
      returned[index] = (next_random() & 1U) != 0U;
      returned_count += returned[index] ? 1U : 0U;
    }
    if (returned_count == 0U) {
      returned[0] = true;
      ++returned_count;
    }
    if (returned_count == allocation_count) {
      returned[allocation_count - 1U] = false;
    }
    for (std::size_t index = allocation_count; index != 0U; --index) {
      const std::size_t selected = index - 1U;
      if (returned[selected]) {
        ASSERT_EQ(
            nalloc_large_try_deallocate(&runtime_, owner_, addresses[selected])
                .outcome,
            NALLOC_LARGE_OK);
      }
    }

    std::array<ModelRange, container_pages> maximal{};
    std::size_t maximal_count = 0U;
    for (std::size_t index = 0U; index < allocation_count;) {
      if (!returned[index]) {
        ++index;
        continue;
      }
      const std::uint32_t first = offsets[index];
      std::uint32_t count = 0U;
      do {
        count += counts[index];
        ++index;
      } while (index < allocation_count && returned[index]);
      maximal[maximal_count++] = {first, count};
    }

    std::array<ModelRange, NALLOC_LARGE_FREE_RANGE_CAPACITY> retained{};
    std::size_t retained_count = 0U;
    for (std::size_t index = 0U; index < maximal_count; ++index) {
      if (retained_count < retained.size()) {
        retained[retained_count++] = maximal[index];
        continue;
      }
      std::size_t smallest = 0U;
      for (std::size_t candidate = 1U; candidate < retained_count;
           ++candidate) {
        if (retained[candidate].count < retained[smallest].count) {
          smallest = candidate;
        }
      }
      if (maximal[index].count > retained[smallest].count) {
        retained[smallest] = maximal[index];
      }
    }
    std::uint32_t largest = 0U;
    for (std::size_t index = 0U; index < retained_count; ++index) {
      if (retained[index].count > largest) {
        largest = retained[index].count;
      }
    }
    ASSERT_NE(largest, 0U);
    const std::uint32_t requested = 1U + next_random() % largest;
    std::uint32_t best_waste = UINT32_MAX;
    for (std::size_t index = 0U; index < retained_count; ++index) {
      if (retained[index].count >= requested &&
          retained[index].count - requested < best_waste) {
        best_waste = retained[index].count - requested;
      }
    }
    ASSERT_NE(best_waste, UINT32_MAX);

    const std::uintptr_t reused = allocate_with_target(requested, target_bytes);
    bool matches_model = false;
    for (std::size_t index = 0U; index < retained_count; ++index) {
      matches_model = matches_model ||
                      (retained[index].count >= requested &&
                       retained[index].count - requested == best_waste &&
                       reused == addresses[0] + static_cast<std::uintptr_t>(
                                                    retained[index].first) *
                                                    layout_.page_size);
    }
    EXPECT_TRUE(matches_model);

    for (std::size_t index = 0U; index < allocation_count; ++index) {
      if (!returned[index]) {
        EXPECT_EQ(
            nalloc_large_try_deallocate(&runtime_, owner_, addresses[index])
                .outcome,
            NALLOC_LARGE_OK);
      }
    }
    EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, reused).outcome,
              NALLOC_LARGE_OK);
    bool has_live = true;
    ASSERT_EQ(
        nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
            .outcome,
        NALLOC_LARGE_OK);
    EXPECT_FALSE(has_live);
  }
}

TEST_F(LargeRuntimePlatform, RemoteReturnAndDrainAvoidPayloadAccess) {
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
    ASSERT_EQ(nalloc_large_try_deallocate(&runtime_,
                                          nalloc_owner_token_make(2U), address)
                  .outcome,
              NALLOC_LARGE_OK);
  }
  EXPECT_EQ(allocate(pages), addresses[0]);
  ASSERT_EQ(nalloc_vm_protect(backend_, addresses[0], bytes,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(
      nalloc_large_try_deallocate(&runtime_, owner_, addresses[0]).outcome,
      NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform,
       ReconciliationKeepsLiveContainerThenRetiresItAfterReturn) {
  require_runtime();
  const std::uintptr_t first = allocate(257U);
  const std::uintptr_t second = allocate(300U);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, first).outcome,
            NALLOC_LARGE_OK);

  bool has_live = false;
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_TRUE(has_live);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(second)),
            NALLOC_PAGE_KIND_SLOT_RANGE);

  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, second).outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_FALSE(has_live);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(second)),
            NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(LargeRuntimePlatform,
       OwnerReconciliationRejectsCorruptCandidateChainWithoutScanningPool) {
  require_runtime();
  constexpr std::uint32_t container_pages = 64U;
  const std::size_t target_bytes =
      static_cast<std::size_t>(container_pages) * layout_.page_size;
  const std::uintptr_t first =
      allocate_with_target(container_pages, target_bytes);
  const nalloc_page_id first_container =
      nalloc_slab_ref_page(active_.container);
  const std::uintptr_t second =
      allocate_with_target(container_pages, target_bytes);
  nalloc_large_container_policy *const first_policy =
      container_policy(first_container);
  ASSERT_EQ(first_policy->linked, 1U);
  first_policy->linked = 0U;

  bool unchanged = true;
  EXPECT_EQ(
      nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &unchanged)
          .outcome,
      NALLOC_LARGE_QUARANTINED);
  EXPECT_TRUE(unchanged);
  ready_ = false;
  (void)first;
  (void)second;
}

TEST_F(LargeRuntimePlatform,
       AbandonedReconciliationFindsContainersWithoutOwnerLocalState) {
  require_runtime();
  const std::uintptr_t address = allocate(257U);
  bool has_live = false;
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  ASSERT_TRUE(has_live);
  ASSERT_TRUE(nalloc_large_active_initialize(&active_));
  ASSERT_EQ(
      nalloc_large_reconcile_abandoned(&runtime_, owner_, &has_live).outcome,
      NALLOC_LARGE_OK);
  EXPECT_TRUE(has_live);

  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, nalloc_owner_token_make(2U),
                                        address)
                .outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(
      nalloc_large_reconcile_abandoned(&runtime_, owner_, &has_live).outcome,
      NALLOC_LARGE_OK);
  EXPECT_FALSE(has_live);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(address)),
            NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(LargeRuntimePlatform,
       EmptyExtentReclaimDecommitsProtectedPayloadAndPublishesFreshState) {
  require_runtime();
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  const std::uintptr_t address = allocate_with_target(64U, target_bytes);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  nalloc_large_partition_route partition{};
  ASSERT_EQ(nalloc_large_partition_try_classify(
                layout_.geometry.profile, nalloc_geometry_chunk_id(container),
                &partition),
            NALLOC_LARGE_PARTITION_CHUNK_LARGE);
  const std::uint32_t extent_pages =
      nalloc_large_zone_record_for(partition.zone)->usable_pages;
  const std::size_t extent_bytes =
      static_cast<std::size_t>(extent_pages) * layout_.page_size;
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
  bool has_live = true;
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  ASSERT_FALSE(has_live);
  ASSERT_EQ(nalloc_vm_protect(
                backend_,
                nalloc_geometry_page_address(&layout_.geometry, container),
                extent_bytes, NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  LargeReclaimVm vm{backend_};
  const nalloc_vm_backend wrapped = large_reclaim_backend(vm);
  const nalloc_large_runtime reclaim_runtime{&layout_, &pool_, &wrapped};
  std::uint32_t reclaimed_pages = 19U;
  ASSERT_EQ(nalloc_large_reclaim_extent(&reclaim_runtime, container,
                                        extent_pages - 1U, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_UNAVAILABLE);
  EXPECT_EQ(reclaimed_pages, 19U);
  EXPECT_EQ(vm.decommit_calls, 0U);

  reclaimed_pages = 0U;
  ASSERT_EQ(nalloc_large_reclaim_extent(&reclaim_runtime, container,
                                        extent_pages, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reclaimed_pages, extent_pages);
  EXPECT_EQ(vm.decommit_calls, 1U);
  EXPECT_EQ(vm.decommit_address,
            nalloc_geometry_page_address(&layout_.geometry, container));
  EXPECT_EQ(vm.decommit_bytes, extent_bytes);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(vm.decommit_address)),
            NALLOC_PAGE_KIND_UNUSED);

  nalloc_large_head_record *head = nullptr;
  ASSERT_TRUE(nalloc_large_plane_resolve(&layout_, container, &head));
  nalloc_large_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_large_head_snapshot_read(head, &snapshot));
  ASSERT_EQ(snapshot.state, NALLOC_LARGE_HEAD_AVAILABLE);
  nalloc_large_head_physical physical{};
  ASSERT_TRUE(nalloc_large_head_physical_read(head, snapshot, &physical));
  EXPECT_EQ(physical.committed_pages, 0U);
  reclaimed_pages = 19U;
  EXPECT_EQ(nalloc_large_reclaim_extent(&reclaim_runtime, container,
                                        extent_pages, &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_UNAVAILABLE);
  EXPECT_EQ(reclaimed_pages, 19U);
  EXPECT_EQ(vm.decommit_calls, 1U);
}

TEST_F(LargeRuntimePlatform,
       DecommitFailureQuarantinesTheExactExtentAndRetainsItsPoolClaim) {
  require_runtime();
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  const std::uintptr_t address = allocate_with_target(64U, target_bytes);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  nalloc_large_partition_route partition{};
  ASSERT_EQ(nalloc_large_partition_try_classify(
                layout_.geometry.profile, nalloc_geometry_chunk_id(container),
                &partition),
            NALLOC_LARGE_PARTITION_CHUNK_LARGE);
  const std::uint32_t extent_pages =
      nalloc_large_zone_record_for(partition.zone)->usable_pages;
  const std::size_t extent_bytes =
      static_cast<std::size_t>(extent_pages) * layout_.page_size;
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
  bool has_live = true;
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  ASSERT_FALSE(has_live);
  ASSERT_EQ(nalloc_vm_protect(
                backend_,
                nalloc_geometry_page_address(&layout_.geometry, container),
                extent_bytes, NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  LargeReclaimVm vm{backend_};
  vm.decommit_status = NALLOC_VM_OUT_OF_MEMORY;
  const nalloc_vm_backend wrapped = large_reclaim_backend(vm);
  const nalloc_large_runtime reclaim_runtime{&layout_, &pool_, &wrapped};
  std::uint32_t reclaimed_pages = 19U;
  const nalloc_large_result reclaimed = nalloc_large_reclaim_extent(
      &reclaim_runtime, container, extent_pages, &reclaimed_pages);
  EXPECT_EQ(reclaimed.outcome, NALLOC_LARGE_QUARANTINED);
  EXPECT_EQ(reclaimed.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(reclaimed_pages, 19U);
  EXPECT_EQ(vm.decommit_calls, 1U);
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor(vm.decommit_address)),
            NALLOC_PAGE_KIND_QUARANTINED);

  nalloc_large_head_record *head = nullptr;
  ASSERT_TRUE(nalloc_large_plane_resolve(&layout_, container, &head));
  nalloc_large_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_large_head_snapshot_read(head, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_LARGE_HEAD_QUARANTINED);
  nalloc_page_id unchanged = nalloc_page_id_invalid();
  EXPECT_FALSE(nalloc_large_pool_try_claim_extent(
      &pool_, partition.zone, partition.group, partition.extent, &unchanged));
}

TEST_F(LargeRuntimePlatform,
       CorruptRetainedPrefixIsQuarantinedBeforeAnyVmOperation) {
  require_runtime();
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  const std::uintptr_t address = allocate_with_target(64U, target_bytes);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  nalloc_large_partition_route partition{};
  ASSERT_EQ(nalloc_large_partition_try_classify(
                layout_.geometry.profile, nalloc_geometry_chunk_id(container),
                &partition),
            NALLOC_LARGE_PARTITION_CHUNK_LARGE);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
  bool has_live = true;
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  ASSERT_FALSE(has_live);
  *descriptor_record(nalloc_geometry_page_address(
      &layout_.geometry, container)) = nalloc_page_descriptor_unused();

  LargeReclaimVm vm{backend_};
  const nalloc_vm_backend wrapped = large_reclaim_backend(vm);
  const nalloc_large_runtime reclaim_runtime{&layout_, &pool_, &wrapped};
  std::uint32_t reclaimed_pages = 19U;
  EXPECT_EQ(nalloc_large_reclaim_extent(&reclaim_runtime, container, UINT32_MAX,
                                        &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_QUARANTINED);
  EXPECT_EQ(reclaimed_pages, 19U);
  EXPECT_EQ(vm.decommit_calls, 0U);
  nalloc_large_head_record *head = nullptr;
  ASSERT_TRUE(nalloc_large_plane_resolve(&layout_, container, &head));
  nalloc_large_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_large_head_snapshot_read(head, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_LARGE_HEAD_QUARANTINED);
  nalloc_page_id unchanged = nalloc_page_id_invalid();
  EXPECT_FALSE(nalloc_large_pool_try_claim_extent(
      &pool_, partition.zone, partition.group, partition.extent, &unchanged));
}

TEST_F(LargeRuntimePlatform,
       PrematurePoolPublicationDoesNotRepublishAnOwnedExtent) {
  require_runtime();
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  const std::uintptr_t address = allocate_with_target(64U, target_bytes);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  nalloc_large_partition_route partition{};
  ASSERT_EQ(nalloc_large_partition_try_classify(
                layout_.geometry.profile, nalloc_geometry_chunk_id(container),
                &partition),
            NALLOC_LARGE_PARTITION_CHUNK_LARGE);
  ASSERT_TRUE(nalloc_large_pool_try_release_extent(&pool_, partition.zone,
                                                   partition.group, container));

  LargeReclaimVm vm{backend_};
  const nalloc_vm_backend wrapped = large_reclaim_backend(vm);
  const nalloc_large_runtime reclaim_runtime{&layout_, &pool_, &wrapped};
  std::uint32_t reclaimed_pages = 19U;
  EXPECT_EQ(nalloc_large_reclaim_extent(&reclaim_runtime, container, UINT32_MAX,
                                        &reclaimed_pages)
                .outcome,
            NALLOC_LARGE_QUARANTINED);
  EXPECT_EQ(reclaimed_pages, 19U);
  EXPECT_EQ(vm.decommit_calls, 0U);
  nalloc_page_id unchanged = nalloc_page_id_invalid();
  EXPECT_FALSE(nalloc_large_pool_try_claim_extent(
      &pool_, partition.zone, partition.group, partition.extent, &unchanged));

  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
  bool has_live = true;
  ASSERT_EQ(nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_FALSE(has_live);
}

TEST_F(LargeRuntimePlatform, TryBoundaryRejectsInteriorAndDuplicateReturns) {
  require_runtime();
  const std::uintptr_t address = allocate(300U);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_,
                                        address + layout_.page_size)
                .outcome,
            NALLOC_LARGE_INVALID);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_INVALID);
}

TEST_F(LargeRuntimePlatform,
       RolloverRejectsCorruptReturnedStartAfterActiveMapping) {
  require_runtime();
  const std::uintptr_t address = allocate(257U);
  ASSERT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, address).outcome,
            NALLOC_LARGE_OK);
  *descriptor_record(address) = nalloc_page_descriptor_unused();

  bool has_live = false;
  EXPECT_EQ(nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live)
                .outcome,
            NALLOC_LARGE_QUARANTINED);
  ready_ = false;
}

TEST_F(LargeRuntimePlatform, ActiveCursorHonorsOverAlignment) {
  require_runtime();
  constexpr std::size_t alignment = std::size_t{4U} * 1024U * 1024U;
  const std::uintptr_t first = allocate(257U);
  const std::uintptr_t aligned = allocate(300U, alignment);
  EXPECT_EQ(aligned % alignment, 0U);
  EXPECT_GT(aligned, first);
  const nalloc_page_id container = nalloc_slab_ref_page(active_.container);
  const nalloc_large_container_policy *const policy =
      container_policy(container);
  ASSERT_EQ(policy->free_range_count, 1U);
  EXPECT_EQ(policy->free_ranges[0].next_slot.value,
            nalloc_geometry_page_id(&layout_.geometry, first).value + 257U);
  EXPECT_EQ(policy->free_ranges[0].available_slots,
            (aligned - first) / layout_.page_size - 257U);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, first).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_try_deallocate(&runtime_, owner_, aligned).outcome,
            NALLOC_LARGE_OK);
}

} // namespace
