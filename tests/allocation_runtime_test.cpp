#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

#include <gtest/gtest.h>

#include "nalloc/internal/allocation_runtime.h"
#include "nalloc/internal/allocation_statistics.h"
#include "nalloc/internal/descriptor_span.h"

namespace {

constexpr std::uint32_t group_count = 2U;
constexpr std::uint16_t slot_count = 8U;

class AllocationRuntimePlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_node_pool_bootstrap(backend_, &layout_,
                                   {0U, group_count, 0U, slot_count}, &pool_)
                .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY ||
        nalloc_large_pool_bootstrap(backend_, &layout_, &large_pool_).outcome !=
            NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const auto *const record =
          nalloc_size_class_record_for(nalloc_class_id_make(value));
      density_[value] = {
          static_cast<std::uint16_t>(
              (nalloc_size_class_slot_count(record) * 3U + 3U) / 4U),
          false, 0U};
    }
    small_ = {&layout_, &pool_, backend_, density_.data(), &large_, 2U, 0U};
    medium_ = {&layout_, &pool_, backend_, 2U, 0U};
    large_ = {&layout_, &large_pool_, backend_};
    runtime_ = {&small_, &medium_, &large_, nalloc_allocation_policy_default()};
    ready_ = nalloc_thread_initialize(&thread_) &&
             nalloc_thread_initialize(&peer_) &&
             nalloc_allocation_runtime_is_canonical(&runtime_);
  }

  void TearDown() override {
    if (peer_.state == NALLOC_THREAD_REGISTERED) {
      EXPECT_EQ(nalloc_thread_close(&small_, &peer_).outcome, NALLOC_SMALL_OK);
    }
    if (thread_.state == NALLOC_THREAD_REGISTERED) {
      EXPECT_EQ(nalloc_thread_close(&small_, &thread_).outcome,
                NALLOC_SMALL_OK);
    }
    if (nalloc_large_pool_has_reservation(&large_pool_)) {
      EXPECT_EQ(nalloc_large_pool_release(backend_, &large_pool_),
                NALLOC_VM_OK);
    }
    if (nalloc_node_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_node_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_runtime(bool register_peer = false) {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap allocation runtime";
    }
    ASSERT_EQ(nalloc_thread_register(&small_, 0U, &thread_).outcome,
              NALLOC_SMALL_OK);
    if (register_peer) {
      ASSERT_EQ(nalloc_thread_register(&small_, 1U, &peer_).outcome,
                NALLOC_SMALL_OK);
    }
  }

  std::uintptr_t allocate(std::size_t size, std::size_t alignment = 16U) {
    std::uintptr_t address = 0U;
    EXPECT_EQ(nalloc_allocation_allocate_checked(&runtime_, &thread_, size,
                                                 alignment, &address)
                  .outcome,
              NALLOC_DISPATCH_OK);
    return address;
  }

  nalloc_page_kind kind_of(std::uintptr_t address) const {
    const nalloc_page_id page =
        nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
    const auto descriptor_address =
        nalloc_geometry_descriptor_unchecked(&layout_.geometry, page);
    // Test follows publication and intentionally inspects shadow metadata.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const auto descriptor =
        *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
    // NOLINTEND(performance-no-int-to-ptr)
    return nalloc_page_descriptor_kind(descriptor);
  }

  // Payload test helpers deliberately retain address/size/value ordering.
  // NOLINTBEGIN(bugprone-easily-swappable-parameters)
  static void fill(std::uintptr_t address, std::size_t bytes,
                   std::uint8_t value) {
    // Tests deliberately exercise caller-visible payload contents.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    std::memset(reinterpret_cast<void *>(address), value, bytes);
    // NOLINTEND(performance-no-int-to-ptr)
  }

  static void expect_bytes(std::uintptr_t address, std::size_t bytes,
                           std::uint8_t value) {
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const auto *const payload = reinterpret_cast<const std::uint8_t *>(address);
    // NOLINTEND(performance-no-int-to-ptr)
    for (std::size_t index = 0U; index < bytes; ++index) {
      ASSERT_EQ(payload[index], value) << "payload offset " << index;
    }
  }
  // NOLINTEND(bugprone-easily-swappable-parameters)

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  nalloc_large_pool large_pool_{};
  std::array<nalloc_slab_density_policy, NALLOC_SIZE_CLASS_COUNT> density_{};
  nalloc_small_runtime small_{};
  nalloc_medium_runtime medium_{};
  nalloc_large_runtime large_{};
  nalloc_allocation_runtime runtime_{};
  nalloc_thread thread_{};
  nalloc_thread peer_{};
  bool ready_{};
};

TEST(AllocationRuntime, FreezesCompactCompositionAndOutcomes) {
  EXPECT_EQ(sizeof(nalloc_allocation_result), 2U);
  EXPECT_EQ(sizeof(nalloc_allocation_runtime), sizeof(void *) * 4U);
  EXPECT_FALSE(nalloc_allocation_runtime_is_canonical(nullptr));
}

TEST(AllocationStatistics, UsesOnlyCallerOwnedColdOutput) {
  EXPECT_EQ(sizeof(nalloc_allocation_owner_statistics),
            NALLOC_ALLOCATION_OWNER_STATISTICS_BYTES);
  EXPECT_EQ(sizeof(nalloc_allocation_large_statistics),
            NALLOC_ALLOCATION_LARGE_STATISTICS_BYTES);
  nalloc_allocation_owner_statistics owner{};
  nalloc_allocation_large_statistics large{};
  owner.chunk_count = 1U;
  large.group_count = 1U;
  EXPECT_FALSE(nalloc_allocation_owner_statistics_snapshot_checked(
      nullptr, nullptr, &owner));
  EXPECT_FALSE(
      nalloc_allocation_large_statistics_snapshot_checked(nullptr, &large));
  EXPECT_EQ(owner.chunk_count, 1U);
  EXPECT_EQ(large.group_count, 1U);
}

TEST_F(AllocationRuntimePlatform, OwnerReclamationRejectsInactiveThread) {
  if (!ready_) {
    GTEST_SKIP() << "platform could not bootstrap allocation runtime";
  }
  const nalloc_retention_policy policy{0U, NALLOC_CHUNK_PAGES, 1U, 1U, 0U};
  const nalloc_retention_result inactive =
      nalloc_allocation_reclaim_owner_checked(&runtime_, &thread_, &policy);
  EXPECT_EQ(inactive.outcome, NALLOC_RETENTION_INVALID);
  EXPECT_EQ(inactive.operation_status, NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(inactive.attempted_pages, 0U);

  require_runtime();
  const nalloc_retention_result missing_policy =
      nalloc_allocation_reclaim_owner_checked(&runtime_, &thread_, nullptr);
  EXPECT_EQ(missing_policy.outcome, NALLOC_RETENTION_INVALID);
  EXPECT_EQ(missing_policy.operation_status, NALLOC_VM_INVALID_ARGUMENT);
}

TEST_F(AllocationRuntimePlatform,
       OwnerReclamationAffectsOnlyRetainedOrdinaryPages) {
  require_runtime();
  const std::uintptr_t small = allocate(64U);
  const nalloc_page_id small_page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, small);
  const std::uintptr_t small_payload =
      nalloc_geometry_page_address_unchecked(&layout_.geometry, small_page);

  nalloc_node_pool_components components{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &components));
  nalloc_chunk_id retained_chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(nalloc_page_arena_acquire_chunk(
                &thread_.domain.arena, components.claim_directory,
                components.claim_groups, components.group_count, &layout_,
                backend_, 0U, 0U, 2U, &retained_chunk)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  const nalloc_page_id retained =
      nalloc_page_id_make(retained_chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  ASSERT_TRUE(nalloc_page_arena_claim_run_checked(
      &thread_.domain.arena, &layout_, retained, NALLOC_CHUNK_PAGES));
  nalloc_descriptor_span_free_state retained_state =
      NALLOC_DESCRIPTOR_SPAN_FRESH;
  ASSERT_EQ(nalloc_page_arena_prepare_reserved_run(
                &thread_.domain.arena, &layout_, backend_, retained,
                NALLOC_CHUNK_PAGES, &retained_state)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  const std::size_t whole_chunk_bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  const std::uintptr_t retained_payload =
      nalloc_geometry_page_address_unchecked(&layout_.geometry, retained);
  ASSERT_EQ(nalloc_vm_commit(backend_, retained_payload, whole_chunk_bytes),
            NALLOC_VM_OK);
  ASSERT_TRUE(nalloc_descriptor_span_mark_retained_checked(&layout_, retained,
                                                           NALLOC_CHUNK_PAGES));
  ASSERT_TRUE(nalloc_page_arena_release_run_checked(
      &thread_.domain.arena, &layout_, retained, NALLOC_CHUNK_PAGES));

  const std::size_t large_size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::uintptr_t large = allocate(large_size);
  std::size_t large_usable = 0U;
  ASSERT_TRUE(
      nalloc_allocation_usable_size_checked(&runtime_, large, &large_usable));
  ASSERT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, large).outcome,
      NALLOC_DISPATCH_OK);

  ASSERT_EQ(nalloc_vm_protect(backend_, small_payload, layout_.page_size,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, retained_payload, whole_chunk_bytes,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, large, large_usable, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  nalloc_allocation_owner_statistics owner_before{};
  nalloc_allocation_large_statistics large_before{};
  ASSERT_TRUE(nalloc_allocation_owner_statistics_snapshot_checked(
      &runtime_, &thread_.domain, &owner_before));
  ASSERT_TRUE(nalloc_allocation_large_statistics_snapshot_checked(
      &runtime_, &large_before));
  ASSERT_EQ(owner_before.ordinary_retained_pages, NALLOC_CHUNK_PAGES);
  const nalloc_active_ref large_reference = thread_.large_active.container;
  ASSERT_FALSE(nalloc_active_ref_is_exhausted(large_reference));
  EXPECT_EQ(large_before.live_extents, 0U);

  const nalloc_retention_policy policy{0U, NALLOC_CHUNK_PAGES,
                                       NALLOC_CHUNK_PAGES, 1U, 0U};
  const nalloc_retention_result reclaimed =
      nalloc_allocation_reclaim_owner_checked(&runtime_, &thread_, &policy);
  EXPECT_EQ(reclaimed.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(reclaimed.retained_pages_observed, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(reclaimed.reclaimed_pages, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(reclaimed.reclaimed_runs, 1U);
  EXPECT_EQ(kind_of(retained_payload), NALLOC_PAGE_KIND_UNUSED);

  nalloc_allocation_owner_statistics owner_after{};
  nalloc_allocation_large_statistics large_after{};
  ASSERT_TRUE(nalloc_allocation_owner_statistics_snapshot_checked(
      &runtime_, &thread_.domain, &owner_after));
  ASSERT_TRUE(nalloc_allocation_large_statistics_snapshot_checked(
      &runtime_, &large_after));
  EXPECT_EQ(owner_after.ordinary_retained_pages, 0U);
  EXPECT_EQ(owner_after.small_live_objects, 1U);
  EXPECT_EQ(large_after.retained_extents, large_before.retained_extents);
  EXPECT_EQ(large_after.retained_payload_pages,
            large_before.retained_payload_pages);

  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, small).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, DispatchesAllRegimesAndReportsUsableSize) {
  require_runtime();
  const std::size_t medium_limit =
      nalloc_allocation_policy_medium_limit(runtime_.policy);
  const std::array<std::size_t, 3U> requests{
      64U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U, medium_limit + 1U};
  const std::array<nalloc_page_kind, 3U> expected_kinds{
      NALLOC_PAGE_KIND_SLAB, NALLOC_PAGE_KIND_PREPARED_RUN,
      NALLOC_PAGE_KIND_PREPARED_RUN};

  for (std::size_t index = 0U; index < requests.size(); ++index) {
    const std::uintptr_t address = allocate(requests[index]);
    ASSERT_NE(address, 0U);
    EXPECT_EQ(kind_of(address), expected_kinds[index]);
    std::size_t usable = 0U;
    ASSERT_TRUE(
        nalloc_allocation_usable_size_checked(&runtime_, address, &usable));
    EXPECT_GE(usable, requests[index]);
    if (expected_kinds[index] == NALLOC_PAGE_KIND_PREPARED_RUN) {
      EXPECT_EQ(usable % layout_.page_size, 0U);
      EXPECT_LT(usable - requests[index], layout_.page_size);
    }
    EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, address)
                  .outcome,
              NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform,
       PreparedMediumConsumesDifferentRunsFromOneUnitSlab) {
  require_runtime();
  const std::size_t exact_size = layout_.page_size * 9U - 1U;
  const std::uintptr_t first = allocate(exact_size);
  const std::uintptr_t second = allocate(exact_size);
  ASSERT_EQ(kind_of(first), NALLOC_PAGE_KIND_PREPARED_RUN);
  ASSERT_EQ(kind_of(second), NALLOC_PAGE_KIND_PREPARED_RUN);
  EXPECT_EQ(second - first, layout_.page_size * 9U);
  EXPECT_EQ(thread_.medium_active.remaining_pages, NALLOC_CHUNK_PAGES - 18U);

  const std::uintptr_t mismatch = allocate(layout_.page_size * 10U - 1U);
  EXPECT_EQ(kind_of(mismatch), NALLOC_PAGE_KIND_PREPARED_RUN);
  EXPECT_EQ(mismatch - second, layout_.page_size * 9U);
  EXPECT_EQ(thread_.medium_active.remaining_pages, NALLOC_CHUNK_PAGES - 28U);

  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, second).outcome,
      NALLOC_DISPATCH_OK);
  const std::uintptr_t reused = allocate(exact_size);
  EXPECT_EQ(reused, mismatch + layout_.page_size * 10U);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, first).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, reused).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, mismatch)
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       PreparedMediumLocalLifoFreeRewindsWithoutTransition) {
  require_runtime();
  const std::size_t size = layout_.page_size * 256U - 1U;
  const std::uintptr_t first = allocate(size);
  const nalloc_unit_slab_active after_allocate = thread_.medium_active;
  ASSERT_EQ(kind_of(first), NALLOC_PAGE_KIND_PREPARED_RUN);
  ASSERT_EQ(nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, first)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(kind_of(first), NALLOC_PAGE_KIND_RETAINED);
  EXPECT_EQ(thread_.medium_active.next_page.value,
            after_allocate.next_page.value - 256U);
  EXPECT_EQ(thread_.medium_active.remaining_pages,
            after_allocate.remaining_pages + 256U);

  const std::uintptr_t reused = allocate(size);
  EXPECT_EQ(reused, first);
  EXPECT_EQ(thread_.medium_active.next_page.value,
            after_allocate.next_page.value);
  EXPECT_EQ(thread_.medium_active.remaining_pages,
            after_allocate.remaining_pages);
  EXPECT_EQ(nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, reused)
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       PreparedMediumExhaustionDrainsOneRemoteWordWithoutPayloadAccess) {
  require_runtime(true);
  const std::size_t size = layout_.page_size * 9U - 1U;
  std::array<std::uintptr_t, NALLOC_UNIT_SLAB_MAX_CELLS> cells{};
  cells[0] = allocate(size);
  const nalloc_page_id first_page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, cells[0]);
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(first_page);
  const nalloc_page_id anchor =
      nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  const nalloc_unit_slab_head *const head =
      nalloc_unit_slab_head_record_unchecked(&layout_, anchor);
  ASSERT_EQ(head->cell_count, NALLOC_CHUNK_PAGES);
  const std::uint16_t allocation_count =
      static_cast<std::uint16_t>(head->cell_count / 9U);
  for (std::uint16_t cell = 1U; cell < allocation_count; ++cell) {
    cells[cell] = allocate(size);
  }

  ASSERT_EQ(nalloc_vm_protect(backend_, cells[0], layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &peer_, cells[0]).outcome,
      NALLOC_DISPATCH_OK);
  const std::uintptr_t reclaimed = allocate(size);
  EXPECT_EQ(reclaimed, cells[0]);
  ASSERT_EQ(nalloc_vm_protect(backend_, cells[0], layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);

  for (std::uint16_t cell = 1U; cell < allocation_count; ++cell) {
    EXPECT_EQ(
        nalloc_allocation_deallocate_checked(&runtime_, &thread_, cells[cell])
            .outcome,
        NALLOC_DISPATCH_OK);
  }
  EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, reclaimed)
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       PreparedMediumCloseRetiresOnlyAfterTheLastCellReturns) {
  require_runtime();
  const std::size_t size = layout_.page_size * 9U - 1U;
  const std::uintptr_t address = allocate(size);
  EXPECT_EQ(nalloc_thread_close(&small_, &thread_).outcome,
            NALLOC_SMALL_NOT_EMPTY);
  EXPECT_EQ(thread_.medium_active.remaining_pages, 0U);
  ASSERT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, address)
                .outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_EQ(nalloc_thread_close(&small_, &thread_).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(kind_of(address), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       AbandonedPreparedMediumGroupIsReapedAfterRemoteReturn) {
  require_runtime(true);
  const std::uintptr_t address = allocate(layout_.page_size * 9U - 1U);
  ASSERT_EQ(nalloc_thread_abandon(&small_, &thread_).outcome, NALLOC_SMALL_OK);
  ASSERT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &peer_, address).outcome,
      NALLOC_DISPATCH_OK);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&small_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  EXPECT_EQ(kind_of(address), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       PreparedLargeConsumesDifferentRunsFromOneContainer) {
  require_runtime();
  const std::size_t first_size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::size_t second_size = first_size + layout_.page_size * 7U;
  const std::uintptr_t first = allocate(first_size);
  const nalloc_active_ref reference = thread_.large_active.container;
  ASSERT_FALSE(nalloc_active_ref_is_exhausted(reference));
  ASSERT_EQ(kind_of(first), NALLOC_PAGE_KIND_PREPARED_RUN);

  const std::uintptr_t second = allocate(second_size);
  EXPECT_NE(second, first);
  const std::size_t first_pages =
      (first_size + layout_.page_size - 1U) / layout_.page_size;
  const std::uint32_t second_pages = static_cast<std::uint32_t>(
      (second_size + layout_.page_size - 1U) / layout_.page_size);
  EXPECT_EQ(second - first, first_pages * layout_.page_size);
  EXPECT_EQ(thread_.large_active.container.value, reference.value);
  EXPECT_EQ(thread_.large_active.live_count, 2U);
  EXPECT_EQ(kind_of(second), NALLOC_PAGE_KIND_PREPARED_RUN);

  const nalloc_prepared_run before_return = thread_.large_active.run;
  ASSERT_EQ(nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, second)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(thread_.large_active.run.next_page.value,
            before_return.next_page.value - second_pages);
  EXPECT_EQ(thread_.large_active.run.remaining_pages,
            before_return.remaining_pages + second_pages);
  EXPECT_EQ(thread_.large_active.live_count, 1U);
  EXPECT_EQ(kind_of(second), NALLOC_PAGE_KIND_RETAINED);

  const std::uintptr_t reused = allocate(second_size);
  EXPECT_EQ(reused, second);
  EXPECT_EQ(thread_.large_active.live_count, 2U);
  ASSERT_EQ(nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, reused)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, first).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       PreparedLargeExhaustionDrainsRemoteWithoutPayloadAccess) {
  require_runtime(true);
  const std::size_t size = layout_.page_size * NALLOC_CHUNK_PAGES;
  constexpr std::size_t cell_count = 8U;
  std::array<std::uintptr_t, cell_count> cells{};
  for (std::uintptr_t &cell : cells) {
    cell = allocate(size);
  }
  const nalloc_active_ref reference = thread_.large_active.container;
  ASSERT_FALSE(nalloc_active_ref_is_exhausted(reference));
  EXPECT_EQ(thread_.large_active.run.remaining_pages, 0U);
  ASSERT_EQ(nalloc_vm_protect(backend_, cells[0], size, NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  for (const std::uintptr_t cell : cells) {
    ASSERT_EQ(
        nalloc_allocation_deallocate_checked(&runtime_, &peer_, cell).outcome,
        NALLOC_DISPATCH_OK);
  }
  EXPECT_EQ(allocate(size), cells[0]);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, cells[0], size, NALLOC_VM_ACCESS_READ_WRITE),
      NALLOC_VM_OK);
  EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, cells[0])
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       PreparedLargeNonLifoReturnDoesNotRewindActiveCursor) {
  require_runtime();
  const std::size_t size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::uintptr_t first = allocate(size);
  const std::uintptr_t second = allocate(size);
  const nalloc_prepared_run before_return = thread_.large_active.run;

  ASSERT_EQ(nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, first)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(thread_.large_active.run.next_page.value,
            before_return.next_page.value);
  EXPECT_EQ(thread_.large_active.run.remaining_pages,
            before_return.remaining_pages);
  EXPECT_EQ(thread_.large_active.live_count, 2U);
  EXPECT_EQ(kind_of(first), NALLOC_PAGE_KIND_PREPARED_RUN);

  ASSERT_EQ(nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, second)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(thread_.large_active.live_count, 1U);
  EXPECT_EQ(kind_of(second), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       PreparedLargeConsumesPreparedTailBeforeCheckingReturnedStarts) {
  require_runtime(true);
  const std::size_t size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  constexpr std::size_t allocation_count = 16U;
  std::array<std::uintptr_t, allocation_count> first{};
  std::array<std::uintptr_t, allocation_count> continued{};
  for (std::uintptr_t &address : first) {
    address = allocate(size);
  }
  nalloc_allocation_large_statistics first_live{};
  ASSERT_TRUE(nalloc_allocation_large_statistics_snapshot_checked(&runtime_,
                                                                  &first_live));
  for (const std::uintptr_t address : first) {
    ASSERT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &peer_, address)
                  .outcome,
              NALLOC_DISPATCH_OK);
  }
  for (std::uintptr_t &address : continued) {
    address = allocate(size);
  }
  nalloc_allocation_large_statistics second_live{};
  ASSERT_TRUE(nalloc_allocation_large_statistics_snapshot_checked(
      &runtime_, &second_live));
  EXPECT_EQ(second_live.available_extents, first_live.available_extents);
  const std::size_t page_count =
      (size + layout_.page_size - 1U) / layout_.page_size;
  const std::size_t prepared_tail_count =
      (NALLOC_LARGE_PREPARED_BYTES_MAX / layout_.page_size - page_count) /
      page_count;
  for (std::size_t index = 0U; index < continued.size(); ++index) {
    const std::uintptr_t address = continued[index];
    bool was_reused = false;
    for (const std::uintptr_t prior : first) {
      was_reused = was_reused || address == prior;
    }
    EXPECT_EQ(was_reused, index >= prepared_tail_count);
    EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, address)
                  .outcome,
              NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform,
       AbandonedPreparedLargeUnitIsReapedAfterRemoteReturn) {
  require_runtime(true);
  const std::size_t size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::uintptr_t address = allocate(size);
  ASSERT_EQ(nalloc_thread_abandon(&small_, &thread_).outcome, NALLOC_SMALL_OK);
  ASSERT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &peer_, address).outcome,
      NALLOC_DISPATCH_OK);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&small_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  EXPECT_EQ(kind_of(address), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       StatisticsDeriveMixedLiveReturnedAndRetainedStateWithoutPayloadAccess) {
  require_runtime(true);
  const std::size_t small_size = 64U;
  const std::size_t medium_size = layout_.page_size * 9U - 1U;
  const std::size_t large_size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::uintptr_t small_live = allocate(small_size);
  const std::uintptr_t small_returned = allocate(small_size);
  const std::uintptr_t medium = allocate(medium_size);
  const std::uintptr_t large = allocate(large_size);
  ASSERT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &peer_, small_returned)
          .outcome,
      NALLOC_DISPATCH_OK);

  const nalloc_class_id small_class = nalloc_size_class_map_small(small_size);
  const nalloc_size_class_record *const small_record =
      nalloc_size_class_record_for(small_class);
  const nalloc_page_id small_page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, small_live);
  const std::uintptr_t small_descriptor_address =
      nalloc_geometry_descriptor_unchecked(&layout_.geometry, small_page);
  // Test deliberately inspects separately mapped descriptor metadata.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor small_descriptor =
      *reinterpret_cast<const nalloc_page_descriptor *>(
          small_descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_page_id small_anchor =
      nalloc_geometry_page_id_in_same_chunk_unchecked(
          small_page, nalloc_page_descriptor_slab_anchor(small_descriptor));
  const std::uintptr_t small_payload =
      nalloc_geometry_page_address_unchecked(&layout_.geometry, small_anchor);
  const std::size_t small_span = nalloc_size_class_slab_bytes(small_record);
  std::size_t large_usable = 0U;
  ASSERT_TRUE(
      nalloc_allocation_usable_size_checked(&runtime_, large, &large_usable));
  ASSERT_EQ(nalloc_vm_protect(backend_, small_payload, small_span,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, medium, layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, large, large_usable, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  nalloc_allocation_owner_statistics owner{};
  ASSERT_TRUE(nalloc_allocation_owner_statistics_snapshot_checked(
      &runtime_, &thread_.domain, &owner));
  EXPECT_EQ(owner.chunk_count, 2U);
  EXPECT_EQ(owner.small_slab_count, 1U);
  EXPECT_EQ(owner.small_live_objects, 1U);
  EXPECT_EQ(owner.small_remote_pending_objects, 1U);
  EXPECT_EQ(owner.small_live_usable_bytes, small_size);
  EXPECT_EQ(owner.medium_live_runs, 1U);
  EXPECT_EQ(owner.medium_remote_pending_runs, 0U);
  EXPECT_EQ(owner.medium_live_requested_bytes, medium_size);
  EXPECT_EQ(owner.medium_live_usable_bytes, layout_.page_size * 9U);
  constexpr std::uint64_t prepared_pages = NALLOC_CHUNK_PAGES;
  EXPECT_EQ(owner.described_payload_pages,
            static_cast<std::uint64_t>(small_record->slab_pages) +
                prepared_pages);
  EXPECT_EQ(owner.committed_payload_pages, owner.described_payload_pages);
  EXPECT_EQ(owner.ordinary_available_pages,
            owner.chunk_count * NALLOC_CHUNK_PAGES -
                owner.described_payload_pages);
  EXPECT_EQ(owner.ordinary_retained_pages, 0U);
  EXPECT_EQ(owner.ordinary_quarantined_pages, 0U);
  EXPECT_EQ(owner.ordinary_unresolved_pages, 0U);

  nalloc_allocation_large_statistics large_statistics{};
  ASSERT_TRUE(nalloc_allocation_large_statistics_snapshot_checked(
      &runtime_, &large_statistics));
  EXPECT_EQ(large_statistics.live_extents, 1U);
  EXPECT_EQ(large_statistics.live_requested_bytes, large_size);
  EXPECT_EQ(large_statistics.live_usable_bytes, large_usable);
  const nalloc_active_ref large_reference = thread_.large_active.container;
  ASSERT_FALSE(nalloc_active_ref_is_exhausted(large_reference));
  EXPECT_EQ(large_statistics.described_payload_pages,
            large_usable / layout_.page_size);
  EXPECT_EQ(large_statistics.committed_payload_pages,
            NALLOC_LARGE_PREPARED_BYTES_MAX / layout_.page_size);
  EXPECT_EQ(large_statistics.retained_payload_pages,
            large_statistics.committed_payload_pages -
                large_usable / layout_.page_size);
  EXPECT_EQ(large_statistics.available_extents + 1U,
            large_statistics.extent_capacity);

  ASSERT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &peer_, medium).outcome,
      NALLOC_DISPATCH_OK);
  ASSERT_TRUE(nalloc_allocation_owner_statistics_snapshot_checked(
      &runtime_, &thread_.domain, &owner));
  EXPECT_EQ(owner.medium_live_runs, 0U);
  EXPECT_EQ(owner.medium_remote_pending_runs, 1U);
  EXPECT_EQ(owner.medium_live_requested_bytes, 0U);
  EXPECT_EQ(owner.medium_live_usable_bytes, 0U);

  ASSERT_EQ(nalloc_vm_protect(backend_, small_payload, small_span,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, medium, layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, large, large_usable,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, small_live)
          .outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, large).outcome,
      NALLOC_DISPATCH_OK);

  ASSERT_TRUE(nalloc_allocation_large_statistics_snapshot_checked(
      &runtime_, &large_statistics));
  EXPECT_EQ(large_statistics.live_extents, 0U);
  EXPECT_EQ(large_statistics.retained_extents, 1U);
  EXPECT_EQ(large_statistics.retained_payload_pages,
            NALLOC_LARGE_PREPARED_BYTES_MAX / layout_.page_size);
  EXPECT_EQ(large_statistics.committed_payload_pages,
            large_statistics.retained_payload_pages);
  EXPECT_EQ(large_statistics.available_extents + 1U,
            large_statistics.extent_capacity);
}

TEST_F(AllocationRuntimePlatform,
       OwnerStatisticsCoversEightChunkProductionCeiling) {
  require_runtime();
  constexpr std::size_t run_count =
      static_cast<std::size_t>(NALLOC_PAGE_ARENA_CHUNK_CAPACITY) * 2U;
  const std::size_t run_bytes = layout_.page_size * 256U;
  std::array<std::uintptr_t, run_count> runs{};
  for (std::uintptr_t &run : runs) {
    run = allocate(run_bytes);
    ASSERT_EQ(
        nalloc_vm_protect(backend_, run, run_bytes, NALLOC_VM_ACCESS_NONE),
        NALLOC_VM_OK);
  }

  nalloc_allocation_owner_statistics statistics{};
  ASSERT_TRUE(nalloc_allocation_owner_statistics_snapshot_checked(
      &runtime_, &thread_.domain, &statistics));
  EXPECT_EQ(statistics.chunk_count, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
  EXPECT_EQ(statistics.medium_live_runs, run_count);
  EXPECT_EQ(statistics.medium_live_requested_bytes, run_count * run_bytes);
  EXPECT_EQ(statistics.medium_live_usable_bytes, run_count * run_bytes);
  EXPECT_EQ(statistics.described_payload_pages,
            NALLOC_PAGE_ARENA_CHUNK_CAPACITY * NALLOC_CHUNK_PAGES);
  EXPECT_EQ(statistics.committed_payload_pages,
            statistics.described_payload_pages);
  EXPECT_EQ(statistics.ordinary_available_pages, 0U);

  for (const std::uintptr_t run : runs) {
    ASSERT_EQ(nalloc_vm_protect(backend_, run, run_bytes,
                                NALLOC_VM_ACCESS_READ_WRITE),
              NALLOC_VM_OK);
    EXPECT_EQ(
        nalloc_allocation_deallocate_checked(&runtime_, &thread_, run).outcome,
        NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform, NormalizesZeroAndHonorsSmallAlignment) {
  require_runtime();
  const std::uintptr_t zero = allocate(0U);
  const std::uintptr_t aligned = allocate(65U, 64U);
  const std::uintptr_t over_aligned = allocate(65U, 8192U);
  EXPECT_EQ(zero % NALLOC_SIZE_CLASS_MIN_ALIGNMENT, 0U);
  EXPECT_EQ(aligned % 64U, 0U);
  EXPECT_EQ(over_aligned % 8192U, 0U);
  EXPECT_EQ(kind_of(over_aligned), NALLOC_PAGE_KIND_PREPARED_RUN);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, zero).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, aligned)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, over_aligned)
          .outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, 0U).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       AlignedAllocEnforcesSizeMultipleAcrossEveryRegime) {
  require_runtime();
  struct AlignedCase {
    std::size_t alignment;
    std::size_t size;
    nalloc_page_kind kind;
  };
  const std::array<AlignedCase, 5U> cases{{
      {1U, 65U, NALLOC_PAGE_KIND_SLAB},
      {64U, 128U, NALLOC_PAGE_KIND_SLAB},
      {4096U, 4096U, NALLOC_PAGE_KIND_SLAB},
      {4096U, 36864U, NALLOC_PAGE_KIND_PREPARED_RUN},
      {8192U, 8192U, NALLOC_PAGE_KIND_PREPARED_RUN},
  }};
  for (const AlignedCase request : cases) {
    std::uintptr_t address = 0U;
    ASSERT_EQ(nalloc_allocation_aligned_alloc_checked(&runtime_, &thread_,
                                                      request.alignment,
                                                      request.size, &address)
                  .outcome,
              NALLOC_DISPATCH_OK);
    EXPECT_EQ(address % request.alignment, 0U);
    EXPECT_EQ(kind_of(address), request.kind);
    EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, address)
                  .outcome,
              NALLOC_DISPATCH_OK);
  }

  std::uintptr_t zero = 0U;
  ASSERT_EQ(nalloc_allocation_aligned_alloc_unchecked(&runtime_, &thread_, 64U,
                                                      0U, &zero)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(zero % 64U, 0U);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, zero).outcome,
      NALLOC_DISPATCH_OK);

  std::uintptr_t ceiling = 0U;
  ASSERT_EQ(nalloc_allocation_aligned_alloc_checked(
                &runtime_, &thread_, NALLOC_LARGE_ZONE_MAX_BYTES, 0U, &ceiling)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(ceiling % NALLOC_LARGE_ZONE_MAX_BYTES, 0U);
  EXPECT_EQ(kind_of(ceiling), NALLOC_PAGE_KIND_PREPARED_RUN);
  EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, ceiling)
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       PosixMemalignAcceptsNonmultipleSizesAcrossEveryRegime) {
  require_runtime();
  struct AlignedCase {
    std::size_t alignment;
    std::size_t size;
    nalloc_page_kind kind;
  };
  const std::array<AlignedCase, 4U> cases{{
      {sizeof(void *), 1U, NALLOC_PAGE_KIND_SLAB},
      {64U, 65U, NALLOC_PAGE_KIND_SLAB},
      {4096U, 32769U, NALLOC_PAGE_KIND_PREPARED_RUN},
      {8192U, 65U, NALLOC_PAGE_KIND_PREPARED_RUN},
  }};
  for (const AlignedCase request : cases) {
    std::uintptr_t address = 0U;
    ASSERT_EQ(nalloc_allocation_posix_memalign_checked(&runtime_, &thread_,
                                                       request.alignment,
                                                       request.size, &address)
                  .outcome,
              NALLOC_DISPATCH_OK);
    EXPECT_EQ(address % request.alignment, 0U);
    EXPECT_EQ(kind_of(address), request.kind);
    EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, address)
                  .outcome,
              NALLOC_DISPATCH_OK);
  }

  std::uintptr_t zero = 0U;
  ASSERT_EQ(nalloc_allocation_posix_memalign_unchecked(
                &runtime_, &thread_, sizeof(void *), 0U, &zero)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(zero % sizeof(void *), 0U);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, zero).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       AlignedApisRejectMalformedAndUnsupportedRequestsWithoutOutput) {
  require_runtime();
  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_aligned_alloc_checked(&runtime_, &thread_, 0U, 0U,
                                                    &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_aligned_alloc_checked(&runtime_, &thread_, 3U, 6U,
                                                    &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_aligned_alloc_checked(&runtime_, &thread_, 64U,
                                                    65U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_aligned_alloc_checked(nullptr, &thread_, 64U, 64U,
                                                    &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  const std::size_t insufficient_alignment = sizeof(void *) / 2U;
  ASSERT_NE(insufficient_alignment, 0U);
  EXPECT_EQ(nalloc_allocation_posix_memalign_checked(
                &runtime_, &thread_, insufficient_alignment, 1U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_posix_memalign_checked(
                &runtime_, &thread_, sizeof(void *) * 3U, 1U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  EXPECT_EQ(nalloc_allocation_aligned_alloc_checked(
                &runtime_, &thread_, 16U,
                (std::size_t{NALLOC_LARGE_ZONE_MAX_BYTES} + 16U), &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(nalloc_allocation_posix_memalign_checked(
                &runtime_, &thread_, sizeof(void *),
                std::size_t{NALLOC_LARGE_ZONE_MAX_BYTES} + 1U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
}

TEST_F(AllocationRuntimePlatform, RejectsMalformedAndInteriorPointers) {
  require_runtime();
  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(
      nalloc_allocation_calloc_checked(nullptr, &thread_, 1U, 64U, &unchanged)
          .outcome,
      NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_reallocate_checked(nullptr, &thread_, 0U, 64U,
                                                 &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_allocate_checked(&runtime_, &thread_, 64U, 24U,
                                               &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_allocate_checked(&runtime_, &thread_,
                                               NALLOC_LARGE_ZONE_MAX_BYTES + 1U,
                                               16U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  const std::uintptr_t address = allocate(64U);
  std::size_t usable = 77U;
  EXPECT_FALSE(
      nalloc_allocation_usable_size_checked(&runtime_, address + 1U, &usable));
  EXPECT_EQ(usable, 77U);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, address + 1U)
          .outcome,
      NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_reallocate_checked(&runtime_, &thread_,
                                                 address + 1U, 128U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, address)
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, RoutesCrossThreadFreesWithoutPayloadAccess) {
  require_runtime(true);
  const std::uintptr_t small = allocate(64U);
  const std::uintptr_t medium = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &peer_, small).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &peer_, medium).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       DerivedPageDeallocationRoutesEveryRegimeWithoutPayloadAccess) {
  require_runtime();
  const std::array<std::size_t, 3U> requests{
      64U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U,
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U};
  for (const std::size_t request : requests) {
    const std::uintptr_t address = allocate(request);
    nalloc_page_id page = nalloc_page_id_invalid();
    ASSERT_TRUE(
        nalloc_geometry_page_id_checked(&layout_.geometry, address, &page));
    std::size_t protected_bytes = 0U;
    if (request > nalloc_allocation_policy_medium_limit(runtime_.policy)) {
      ASSERT_TRUE(nalloc_allocation_usable_size_checked(&runtime_, address,
                                                        &protected_bytes));
      ASSERT_EQ(nalloc_vm_protect(backend_, address, protected_bytes,
                                  NALLOC_VM_ACCESS_NONE),
                NALLOC_VM_OK);
    }
    EXPECT_EQ(nalloc_allocation_deallocate_page_unchecked(&runtime_, &thread_,
                                                          address, page)
                  .outcome,
              NALLOC_DISPATCH_OK);
    if (protected_bytes != 0U) {
      ASSERT_EQ(nalloc_vm_protect(backend_, address, protected_bytes,
                                  NALLOC_VM_ACCESS_READ_WRITE),
                NALLOC_VM_OK);
    }
  }
}

TEST_F(AllocationRuntimePlatform, CallocChecksOverflowAndZeroesEveryRegime) {
  require_runtime();
  const std::array<std::size_t, 3U> requests{
      64U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U,
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U};
  for (const std::size_t request : requests) {
    std::uintptr_t first = 0U;
    ASSERT_EQ(nalloc_allocation_calloc_checked(&runtime_, &thread_, 1U, request,
                                               &first)
                  .outcome,
              NALLOC_DISPATCH_OK);
    expect_bytes(first, request, 0U);
    fill(first, request, UINT8_C(0xa5));
    ASSERT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, first)
                  .outcome,
              NALLOC_DISPATCH_OK);

    std::uintptr_t reused = 0U;
    ASSERT_EQ(nalloc_allocation_calloc_checked(&runtime_, &thread_, request, 1U,
                                               &reused)
                  .outcome,
              NALLOC_DISPATCH_OK);
    expect_bytes(reused, request, 0U);
    EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, reused)
                  .outcome,
              NALLOC_DISPATCH_OK);
  }

  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_calloc_checked(
                &runtime_, &thread_, std::numeric_limits<std::size_t>::max(),
                2U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_calloc_checked(&runtime_, &thread_, 1U,
                                             NALLOC_LARGE_ZONE_MAX_BYTES + 1U,
                                             &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  std::uintptr_t zero = 0U;
  ASSERT_EQ(
      nalloc_allocation_calloc_checked(&runtime_, &thread_, 0U, 99U, &zero)
          .outcome,
      NALLOC_DISPATCH_OK);
  expect_bytes(zero, 1U, 0U);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, zero).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, ReallocMovesAcrossRegimesAndPreservesData) {
  require_runtime();
  std::uintptr_t current = allocate(64U);
  fill(current, 64U, UINT8_C(0x5a));

  std::uintptr_t moved = 0U;
  const std::size_t medium_size = NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U;
  ASSERT_EQ(nalloc_allocation_reallocate_checked(&runtime_, &thread_, current,
                                                 medium_size, &moved)
                .outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_NE(moved, current);
  EXPECT_EQ(kind_of(moved), NALLOC_PAGE_KIND_PREPARED_RUN);
  expect_bytes(moved, 64U, UINT8_C(0x5a));
  fill(moved, 256U, UINT8_C(0x3c));

  current = moved;
  const std::size_t large_size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  ASSERT_EQ(nalloc_allocation_reallocate_checked(&runtime_, &thread_, current,
                                                 large_size, &moved)
                .outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_NE(moved, current);
  EXPECT_EQ(kind_of(moved), NALLOC_PAGE_KIND_PREPARED_RUN);
  expect_bytes(moved, 256U, UINT8_C(0x3c));
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, moved).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       ReallocKeepsPreparedMediumCapacityAndMovesOnlyOnGrowth) {
  require_runtime();
  const std::size_t initial_size = layout_.page_size * 9U - 1U;
  const std::uintptr_t original = allocate(initial_size);
  ASSERT_EQ(kind_of(original), NALLOC_PAGE_KIND_PREPARED_RUN);
  fill(original, initial_size, UINT8_C(0x4d));

  std::uintptr_t resized = 0U;
  ASSERT_EQ(nalloc_allocation_reallocate_checked(&runtime_, &thread_, original,
                                                 layout_.page_size * 4U - 1U,
                                                 &resized)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(resized, original);
  expect_bytes(resized, initial_size, UINT8_C(0x4d));

  std::uintptr_t moved = 0U;
  ASSERT_EQ(nalloc_allocation_reallocate_checked(&runtime_, &thread_, resized,
                                                 layout_.page_size * 20U - 1U,
                                                 &moved)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_NE(moved, original);
  expect_bytes(moved, initial_size, UINT8_C(0x4d));
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, moved).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, ReallocReusesCapacityAndImplementsZeroSize) {
  require_runtime();
  const std::array<std::size_t, 3U> requests{
      65U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U,
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U};
  for (const std::size_t request : requests) {
    const std::uintptr_t original = allocate(request);
    fill(original, request, UINT8_C(0x69));
    std::size_t usable = 0U;
    ASSERT_TRUE(
        nalloc_allocation_usable_size_checked(&runtime_, original, &usable));
    ASSERT_GE(usable, request);
    std::uintptr_t resized = 0U;
    ASSERT_EQ(nalloc_allocation_reallocate_checked(&runtime_, &thread_,
                                                   original, usable, &resized)
                  .outcome,
              NALLOC_DISPATCH_OK);
    EXPECT_EQ(resized, original);
    expect_bytes(resized, request, UINT8_C(0x69));
    EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, resized)
                  .outcome,
              NALLOC_DISPATCH_OK);
  }

  std::uintptr_t from_null = 0U;
  ASSERT_EQ(nalloc_allocation_reallocate_checked(&runtime_, &thread_, 0U, 64U,
                                                 &from_null)
                .outcome,
            NALLOC_DISPATCH_OK);
  std::uintptr_t released = std::uintptr_t{0x1234};
  ASSERT_EQ(nalloc_allocation_reallocate_checked(&runtime_, &thread_, from_null,
                                                 0U, &released)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(released, 0U);
  EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, from_null)
                .outcome,
            NALLOC_DISPATCH_INVALID);
}

TEST_F(AllocationRuntimePlatform, ReallocFailurePreservesOldObjectAndOutput) {
  require_runtime();
  const std::uintptr_t original = allocate(64U);
  fill(original, 64U, UINT8_C(0xc3));
  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_reallocate_checked(
                &runtime_, &thread_, original, NALLOC_LARGE_ZONE_MAX_BYTES + 1U,
                &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  expect_bytes(original, 64U, UINT8_C(0xc3));
  EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, original)
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       TrustedCallocAndReallocHonorRegisteredThreadContract) {
  require_runtime();
  std::uintptr_t original = 0U;
  ASSERT_EQ(nalloc_allocation_calloc_unchecked(&runtime_, &thread_, 4U, 16U,
                                               &original)
                .outcome,
            NALLOC_DISPATCH_OK);
  expect_bytes(original, 64U, 0U);
  fill(original, 64U, UINT8_C(0x7d));

  std::uintptr_t moved = 0U;
  ASSERT_EQ(nalloc_allocation_reallocate_unchecked(
                &runtime_, &thread_, original,
                NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U, &moved)
                .outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_NE(moved, original);
  EXPECT_EQ(kind_of(moved), NALLOC_PAGE_KIND_PREPARED_RUN);
  expect_bytes(moved, 64U, UINT8_C(0x7d));

  std::size_t usable = 0U;
  ASSERT_TRUE(nalloc_allocation_usable_size_checked(&runtime_, moved, &usable));
  std::uintptr_t same = 0U;
  ASSERT_EQ(nalloc_allocation_reallocate_unchecked(&runtime_, &thread_, moved,
                                                   usable, &same)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(same, moved);
  expect_bytes(same, 64U, UINT8_C(0x7d));

  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_calloc_unchecked(
                &runtime_, &thread_, std::numeric_limits<std::size_t>::max(),
                2U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, same).outcome,
      NALLOC_DISPATCH_OK);
}

} // namespace
