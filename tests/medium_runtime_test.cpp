#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/medium_runtime.h"
#include "nalloc/internal/page_bitmap.h"
#include "nalloc/internal/registry_plane.h"
#include "nalloc/internal/run_plane.h"
#include "nalloc/internal/small_runtime.h"
#include "test-support/run_head_records.h"

namespace {

constexpr std::uint32_t medium_group_count = 2U;
constexpr std::uint16_t medium_slot_count = 8U;

struct FailingCommitBackend {
  const nalloc_vm_backend *inner{};
  std::size_t calls{};
  std::size_t fail_on{};
  std::size_t advice_calls{};
};

nalloc_vm_status fail_selected_commit(void *raw_context, std::uintptr_t address,
                                      std::size_t bytes) {
  auto *const context = static_cast<FailingCommitBackend *>(raw_context);
  if (context == nullptr || context->inner == nullptr) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  if (context->calls++ == context->fail_on) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  return context->inner->commit(context->inner->context, address, bytes);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status record_huge_advice(void *raw_context, std::uintptr_t address,
                                    std::size_t bytes,
                                    nalloc_vm_huge_page_mode mode) {
  auto *const context = static_cast<FailingCommitBackend *>(raw_context);
  if (context == nullptr || context->inner == nullptr || address == 0U ||
      bytes == 0U || mode != NALLOC_VM_HUGE_PAGE_PREFER) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  ++context->advice_calls;
  return NALLOC_VM_OK;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

class MediumRuntimePlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_node_pool_bootstrap(
            backend_, &layout_, {0U, medium_group_count, 0U, medium_slot_count},
            &pool_)
                .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const std::uint16_t slots = nalloc_size_class_slot_count(
          nalloc_size_class_record_for(nalloc_class_id_make(value)));
      density_[value] = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U),
                         false, 0U};
    }
    small_runtime_ = {&layout_, &pool_, backend_, density_.data(), 2U, 0U};
    medium_runtime_ = {&layout_, &pool_, backend_, 2U, 0U};
    ready_ = nalloc_small_thread_initialize(&owner_) &&
             nalloc_small_thread_initialize(&peer_) &&
             nalloc_medium_runtime_is_canonical(&medium_runtime_);
  }

  void TearDown() override {
    if (peer_.state == NALLOC_SMALL_THREAD_REGISTERED) {
      EXPECT_EQ(nalloc_small_thread_close(&small_runtime_, &peer_).outcome,
                NALLOC_SMALL_OK);
    }
    if (owner_.state == NALLOC_SMALL_THREAD_REGISTERED) {
      static_cast<void>(
          nalloc_medium_drain_returned(&medium_runtime_, &owner_.domain));
      static_cast<void>(nalloc_small_thread_close(&small_runtime_, &owner_));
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
      GTEST_SKIP() << "platform could not bootstrap medium runtime";
    }
    ASSERT_EQ(
        nalloc_small_thread_register(&small_runtime_, 0U, &owner_).outcome,
        NALLOC_SMALL_OK);
    if (register_peer) {
      ASSERT_EQ(
          nalloc_small_thread_register(&small_runtime_, 1U, &peer_).outcome,
          NALLOC_SMALL_OK);
    }
  }

  std::uintptr_t allocate(std::size_t size) {
    std::uintptr_t address = 0U;
    EXPECT_EQ(nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U, 0U,
                                     size, &address)
                  .outcome,
              NALLOC_MEDIUM_OK);
    return address;
  }

  nalloc_page_id acquire_empty_chunk() {
    nalloc_node_pool_components components{};
    EXPECT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &components));
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    EXPECT_EQ(nalloc_page_arena_acquire_chunk(
                  &owner_.domain.arena, components.claim_directory,
                  components.claim_groups, components.group_count, &layout_,
                  backend_, 0U, 0U, 2U, &chunk)
                  .outcome,
              NALLOC_PAGE_ARENA_OK);
    return nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  }

  nalloc_medium_runtime failing_runtime(FailingCommitBackend *failure,
                                        nalloc_vm_backend *wrapper) {
    *wrapper = *backend_;
    wrapper->context = failure;
    wrapper->commit = fail_selected_commit;
    wrapper->advise_huge = record_huge_advice;
    return {&layout_, &pool_, wrapper, 2U, 0U};
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  std::array<nalloc_slab_density_policy, NALLOC_SIZE_CLASS_COUNT> density_{};
  nalloc_small_runtime small_runtime_{};
  nalloc_medium_runtime medium_runtime_{};
  nalloc_small_thread owner_{};
  nalloc_small_thread peer_{};
  bool ready_{};
};

TEST(MediumRuntime, FreezesCompactContextAndResultLayouts) {
  EXPECT_EQ(sizeof(nalloc_medium_result), 4U);
  EXPECT_EQ(sizeof(nalloc_medium_runtime), NALLOC_MEDIUM_RUNTIME_BYTES);
  EXPECT_EQ(sizeof(nalloc_medium_runtime), sizeof(void *) * 3U + 8U);
  EXPECT_FALSE(nalloc_medium_runtime_is_canonical(nullptr));
  const nalloc_medium_runtime empty{};
  EXPECT_FALSE(nalloc_medium_runtime_is_canonical(&empty));

  std::uintptr_t unchanged = std::uintptr_t{0x7070};
  EXPECT_EQ(nalloc_medium_allocate(nullptr, nullptr, 0U, 0U, 8192U, &unchanged)
                .outcome,
            NALLOC_MEDIUM_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x7070});
  EXPECT_EQ(nalloc_medium_deallocate(nullptr, nullptr, unchanged).outcome,
            NALLOC_MEDIUM_INVALID);
  EXPECT_EQ(
      nalloc_medium_resize_in_place(nullptr, nullptr, unchanged, 8192U).outcome,
      NALLOC_MEDIUM_INVALID);
  EXPECT_EQ(nalloc_medium_drain_returned(nullptr, nullptr).outcome,
            NALLOC_MEDIUM_INVALID);
  bool unchanged_live = true;
  EXPECT_EQ(nalloc_medium_reconcile_abandoned(nullptr, nullptr, &unchanged_live)
                .outcome,
            NALLOC_MEDIUM_INVALID);
  EXPECT_TRUE(unchanged_live);
}

TEST_F(MediumRuntimePlatform, RejectsUnsupportedSizesAndPreservesOutput) {
  require_runtime();
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x7171};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U, 0U, 0U,
                                   &unchanged)
                .outcome,
            NALLOC_MEDIUM_UNSUPPORTED_SIZE);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U, 0U,
                                   layout_.page_size, &unchanged)
                .outcome,
            NALLOC_MEDIUM_UNSUPPORTED_SIZE);
  EXPECT_EQ(unchanged, sentinel);
  const std::size_t too_large = layout_.page_size * (NALLOC_CHUNK_PAGES + 1U);
  EXPECT_EQ(nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U, 0U,
                                   too_large, &unchanged)
                .outcome,
            NALLOC_MEDIUM_UNSUPPORTED_SIZE);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(nalloc_medium_allocate(&medium_runtime_, &owner_.domain,
                                   medium_group_count, 0U,
                                   layout_.page_size + 1U, &unchanged)
                .outcome,
            NALLOC_MEDIUM_INVALID);
  EXPECT_EQ(unchanged, sentinel);
}

TEST_F(MediumRuntimePlatform,
       LocalAllocateAndFreeUseOnlyExternalMetadataBookkeeping) {
  require_runtime();
  constexpr std::size_t requested = 100000U;
  const std::uintptr_t address = allocate(requested);
  ASSERT_NE(address, 0U);
  EXPECT_EQ(address % layout_.page_size, 0U);

  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
  nalloc_run_head_record *record = nullptr;
  ASSERT_TRUE(nalloc_run_plane_resolve(&layout_, page, &record));
  nalloc_run_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(record, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_LIVE);
  nalloc_run_head_fields fields{};
  ASSERT_TRUE(nalloc_run_head_fields_read(record,
                                          {snapshot.owner, snapshot.generation},
                                          NALLOC_RUN_HEAD_LIVE, &fields));
  EXPECT_EQ(fields.usable_size, requested);
  EXPECT_EQ(fields.page_count, 25U);
  EXPECT_EQ(fields.flags,
            NALLOC_RUN_HEAD_FLAG_COMMITTED | NALLOC_RUN_HEAD_FLAG_ZEROED);

  const std::size_t span_bytes =
      static_cast<std::size_t>(fields.page_count) * layout_.page_size;
  ASSERT_EQ(
      nalloc_vm_protect(backend_, address, span_bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);
  const nalloc_medium_result freed =
      nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address);
  ASSERT_EQ(nalloc_vm_protect(backend_, address, span_bytes,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(freed.outcome, NALLOC_MEDIUM_OK);

  const std::uintptr_t reused = allocate(requested);
  EXPECT_EQ(reused, address);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, reused)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_EQ(nalloc_small_thread_close(&small_runtime_, &owner_).outcome,
            NALLOC_SMALL_OK);
}

TEST_F(MediumRuntimePlatform,
       SameOwnerResizeGrowsAndReturnsOnlyTheAdjacentSuffix) {
  require_runtime();
  const std::size_t initial_size = layout_.page_size * 9U - 1U;
  const std::uintptr_t address = allocate(initial_size);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  *reinterpret_cast<std::uint8_t *>(address) = UINT8_C(0x5a);
  ASSERT_EQ(nalloc_vm_protect(backend_, address, layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  ASSERT_EQ(nalloc_medium_resize_in_place(&medium_runtime_, &owner_.domain,
                                          address, layout_.page_size * 20U - 1U)
                .outcome,
            NALLOC_MEDIUM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, address, layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  std::size_t usable = 0U;
  ASSERT_TRUE(nalloc_medium_usable_size(&medium_runtime_, address, &usable));
  EXPECT_EQ(usable, layout_.page_size * 20U);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(address), UINT8_C(0x5a));

  ASSERT_EQ(nalloc_vm_protect(backend_, address, layout_.page_size * 20U,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_medium_resize_in_place(&medium_runtime_, &owner_.domain,
                                          address, layout_.page_size * 5U - 1U)
                .outcome,
            NALLOC_MEDIUM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, address, layout_.page_size * 20U,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  ASSERT_TRUE(nalloc_medium_usable_size(&medium_runtime_, address, &usable));
  EXPECT_EQ(usable, layout_.page_size * 5U);

  const std::uintptr_t suffix = allocate(layout_.page_size * 4U);
  EXPECT_EQ(suffix, address + layout_.page_size * 5U);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, suffix)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);
}

TEST_F(MediumRuntimePlatform,
       ResizeWithoutAdjacentCapacityLeavesTheOldRunLive) {
  require_runtime(true);
  const std::size_t initial_size = layout_.page_size * 9U;
  const std::uintptr_t address = allocate(initial_size);
  EXPECT_EQ(nalloc_medium_resize_in_place(&medium_runtime_, &owner_.domain,
                                          address, layout_.page_size)
                .outcome,
            NALLOC_MEDIUM_UNSUPPORTED_SIZE);
  EXPECT_EQ(nalloc_medium_resize_in_place(&medium_runtime_, &peer_.domain,
                                          address, layout_.page_size * 20U)
                .outcome,
            NALLOC_MEDIUM_UNAVAILABLE);
  const std::uintptr_t blocker = allocate(layout_.page_size * 4U);
  ASSERT_EQ(blocker, address + initial_size);

  EXPECT_EQ(nalloc_medium_resize_in_place(&medium_runtime_, &owner_.domain,
                                          address, layout_.page_size * 20U)
                .outcome,
            NALLOC_MEDIUM_UNAVAILABLE);
  std::size_t usable = 0U;
  ASSERT_TRUE(nalloc_medium_usable_size(&medium_runtime_, address, &usable));
  EXPECT_EQ(usable, initial_size);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, blocker)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);
}

TEST_F(MediumRuntimePlatform,
       ResizeCommitFailurePreservesOldShapeAndQuarantinesOnlySuffix) {
  require_runtime();
  const std::size_t initial_size = layout_.page_size * 9U;
  const std::uintptr_t address = allocate(initial_size);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  *reinterpret_cast<std::uint8_t *>(address) = UINT8_C(0xa6);

  FailingCommitBackend failure{backend_, 0U, 0U};
  nalloc_vm_backend wrapper{};
  nalloc_medium_runtime failing = failing_runtime(&failure, &wrapper);
  const nalloc_medium_result resized = nalloc_medium_resize_in_place(
      &failing, &owner_.domain, address, layout_.page_size * 20U);
  EXPECT_EQ(resized.outcome, NALLOC_MEDIUM_FAILED);
  EXPECT_EQ(resized.operation_status, NALLOC_VM_SYSTEM_ERROR);

  std::size_t usable = 0U;
  ASSERT_TRUE(nalloc_medium_usable_size(&medium_runtime_, address, &usable));
  EXPECT_EQ(usable, initial_size);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(address), UINT8_C(0xa6));
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);
}

TEST_F(MediumRuntimePlatform,
       RemoteReturnAndOwnerDrainNeverAccessProtectedPayload) {
  require_runtime(true);
  constexpr std::size_t requested = 131072U;
  const std::uintptr_t address = allocate(requested);
  const std::size_t span_bytes = requested;
  ASSERT_EQ(
      nalloc_vm_protect(backend_, address, span_bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &peer_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);
  const nalloc_medium_result drained =
      nalloc_medium_drain_returned(&medium_runtime_, &owner_.domain);
  EXPECT_EQ(drained.outcome, NALLOC_MEDIUM_OK);
  EXPECT_EQ(drained.reclaimed_count, 1U);

  ASSERT_EQ(nalloc_vm_protect(backend_, address, span_bytes,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  const std::uintptr_t reused = allocate(requested);
  EXPECT_EQ(reused, address);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, reused)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_EQ(nalloc_small_thread_close(&small_runtime_, &peer_).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_small_thread_close(&small_runtime_, &owner_).outcome,
            NALLOC_SMALL_OK);
}

TEST_F(MediumRuntimePlatform,
       AbandonedReconciliationClassifiesLiveThenDrainsReturnedRunExternally) {
  require_runtime(true);
  constexpr std::size_t requested = 131072U;
  const std::uintptr_t address = allocate(requested);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, address, requested, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  bool has_live = false;
  nalloc_medium_result reconciled = nalloc_medium_reconcile_abandoned(
      &medium_runtime_, &owner_.domain, &has_live);
  EXPECT_EQ(reconciled.outcome, NALLOC_MEDIUM_OK);
  EXPECT_EQ(reconciled.reclaimed_count, 0U);
  EXPECT_TRUE(has_live);

  ASSERT_EQ(nalloc_medium_deallocate(&medium_runtime_, &peer_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);
  has_live = true;
  reconciled = nalloc_medium_reconcile_abandoned(&medium_runtime_,
                                                 &owner_.domain, &has_live);
  EXPECT_EQ(reconciled.outcome, NALLOC_MEDIUM_OK);
  EXPECT_EQ(reconciled.reclaimed_count, 1U);
  EXPECT_FALSE(has_live);

  ASSERT_EQ(nalloc_vm_protect(backend_, address, requested,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
}

TEST_F(MediumRuntimePlatform,
       AbandonedReconciliationCoversEightChunkProductionCeiling) {
  require_runtime();
  constexpr std::size_t run_count = NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
  const std::size_t requested = layout_.page_size * NALLOC_CHUNK_PAGES;
  std::array<std::uintptr_t, run_count> addresses{};
  for (std::uintptr_t &address : addresses) {
    address = allocate(requested);
  }
  ASSERT_EQ(owner_.domain.arena.chunk_count, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);

  bool has_live = false;
  EXPECT_EQ(nalloc_medium_reconcile_abandoned(&medium_runtime_, &owner_.domain,
                                              &has_live)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_TRUE(has_live);
  for (const std::uintptr_t address : addresses) {
    ASSERT_EQ(
        nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address)
            .outcome,
        NALLOC_MEDIUM_OK);
  }
  has_live = true;
  EXPECT_EQ(nalloc_medium_reconcile_abandoned(&medium_runtime_, &owner_.domain,
                                              &has_live)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_FALSE(has_live);
}

TEST_F(MediumRuntimePlatform, FullChunkAppliesAvailableHugePagePolicy) {
  require_runtime();
  const std::size_t requested = layout_.page_size * NALLOC_CHUNK_PAGES;
  layout_.huge_page_size = requested;
  layout_.vm_capabilities |=
      NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE;
  FailingCommitBackend recording{backend_, 0U,
                                 std::numeric_limits<std::size_t>::max()};
  nalloc_vm_backend wrapper{};
  nalloc_medium_runtime advised = failing_runtime(&recording, &wrapper);
  std::uintptr_t address = 0U;
  ASSERT_EQ(nalloc_medium_allocate(&advised, &owner_.domain, 0U, 0U, requested,
                                   &address)
                .outcome,
            NALLOC_MEDIUM_OK);
  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
  std::uintptr_t bitmap_address = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_chunk_record_checked(
      &layout_, nalloc_geometry_chunk_id_unchecked(page), &bitmap_address));
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const auto *const bitmap =
      reinterpret_cast<const nalloc_chunk_page_bitmap *>(bitmap_address);
  // NOLINTEND(performance-no-int-to-ptr)
  EXPECT_EQ(recording.advice_calls, 1U);
  EXPECT_EQ(bitmap->huge_page_advised, 1U);
  EXPECT_TRUE(nalloc_chunk_page_bitmap_is_canonical(bitmap));
  EXPECT_EQ(nalloc_medium_deallocate(&advised, &owner_.domain, address).outcome,
            NALLOC_MEDIUM_OK);
}

TEST_F(MediumRuntimePlatform,
       LiveAbandonedMediumRunIsRepublishedUntilFinalRemoteReturn) {
  require_runtime(true);
  constexpr std::size_t requested = 131072U;
  const std::uintptr_t address = allocate(requested);
  const nalloc_owner_token owner = owner_.domain.arena.owner;
  ASSERT_EQ(
      nalloc_vm_protect(backend_, address, requested, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  ASSERT_EQ(nalloc_small_thread_abandon(&small_runtime_, &owner_).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(
      nalloc_small_reaper_try_reclaim(&small_runtime_, &reaper, 0U, 1U).outcome,
      NALLOC_SMALL_NOT_EMPTY);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);

  nalloc_owner_registry_record *registry = nullptr;
  ASSERT_TRUE(nalloc_registry_plane_resolve_token(&layout_, owner, &registry));
  nalloc_owner_registry_snapshot snapshot{};
  ASSERT_TRUE(nalloc_owner_registry_snapshot_read(registry, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_OWNER_REGISTRY_ABANDONED);

  ASSERT_EQ(nalloc_medium_deallocate(&medium_runtime_, &peer_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_EQ(
      nalloc_small_reaper_try_reclaim(&small_runtime_, &reaper, 0U, 1U).outcome,
      NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  ASSERT_EQ(nalloc_vm_protect(backend_, address, requested,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
}

TEST_F(MediumRuntimePlatform,
       CorruptAbandonedMediumRunQuarantinesExactStableDomain) {
  require_runtime();
  const std::uintptr_t address = allocate(65537U);
  const nalloc_owner_token owner = owner_.domain.arena.owner;
  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
  nalloc_run_head_record *run = nullptr;
  ASSERT_TRUE(nalloc_run_plane_resolve(&layout_, page, &run));
  ASSERT_TRUE(nalloc_test_run_head_corrupt_usable_size(run, UINT32_MAX));

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  ASSERT_EQ(nalloc_small_thread_abandon(&small_runtime_, &owner_).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(
      nalloc_small_reaper_try_reclaim(&small_runtime_, &reaper, 0U, 1U).outcome,
      NALLOC_SMALL_QUARANTINED);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_CLAIMED);

  nalloc_owner_registry_record *registry = nullptr;
  ASSERT_TRUE(nalloc_registry_plane_resolve_token(&layout_, owner, &registry));
  nalloc_owner_registry_snapshot snapshot{};
  ASSERT_TRUE(nalloc_owner_registry_snapshot_read(registry, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_OWNER_REGISTRY_QUARANTINED);
}

TEST_F(MediumRuntimePlatform,
       ConcurrentFinalMediumReturnsRaceWithReaperWithoutLoss) {
  require_runtime(true);
  constexpr std::size_t run_count = 64U;
  constexpr std::size_t publisher_count = 4U;
  const std::size_t requested = layout_.page_size * NALLOC_RUN_HEAD_MIN_PAGES;
  std::array<std::uintptr_t, run_count> addresses{};
  for (std::uintptr_t &address : addresses) {
    address = allocate(requested);
  }

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  ASSERT_EQ(nalloc_small_thread_abandon(&small_runtime_, &owner_).outcome,
            NALLOC_SMALL_OK);

  std::atomic<std::size_t> next{0U};
  std::atomic<std::size_t> completed{0U};
  std::atomic<std::size_t> failures{0U};
  std::array<std::thread, publisher_count> publishers;
  for (std::thread &publisher : publishers) {
    publisher = std::thread([&] {
      for (;;) {
        const std::size_t index = next.fetch_add(1U, std::memory_order_relaxed);
        if (index >= addresses.size()) {
          break;
        }
        if (nalloc_medium_deallocate(&medium_runtime_, &peer_.domain,
                                     addresses[index])
                .outcome != NALLOC_MEDIUM_OK) {
          failures.fetch_add(1U, std::memory_order_relaxed);
        }
      }
      completed.fetch_add(1U, std::memory_order_release);
    });
  }

  bool reclaimed = false;
  constexpr std::size_t attempt_limit = 100000U;
  for (std::size_t attempt = 0U; attempt < attempt_limit && !reclaimed;
       ++attempt) {
    const nalloc_small_result result =
        nalloc_small_reaper_try_reclaim(&small_runtime_, &reaper, 0U, 1U);
    if (result.outcome != NALLOC_SMALL_NOT_EMPTY &&
        result.outcome != NALLOC_SMALL_OK) {
      ADD_FAILURE() << "unexpected reaper outcome "
                    << static_cast<unsigned>(result.outcome);
      break;
    }
    reclaimed = result.outcome == NALLOC_SMALL_OK;
    if (!reclaimed) {
      std::this_thread::yield();
    }
  }
  for (std::thread &publisher : publishers) {
    publisher.join();
  }
  if (!reclaimed) {
    reclaimed =
        nalloc_small_reaper_try_reclaim(&small_runtime_, &reaper, 0U, 1U)
            .outcome == NALLOC_SMALL_OK;
  }
  EXPECT_EQ(completed.load(std::memory_order_acquire), publisher_count);
  EXPECT_EQ(failures.load(std::memory_order_relaxed), 0U);
  EXPECT_TRUE(reclaimed);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
}

TEST_F(MediumRuntimePlatform, AllocationDrainsReturnedFullChunkBeforeRefill) {
  require_runtime(true);
  const std::size_t requested = layout_.page_size * NALLOC_CHUNK_PAGES;
  const std::uintptr_t address = allocate(requested);
  ASSERT_EQ(owner_.domain.arena.chunk_count, 1U);
  ASSERT_EQ(nalloc_medium_deallocate(&medium_runtime_, &peer_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);

  std::uintptr_t reused = 0U;
  const nalloc_medium_result allocated = nalloc_medium_allocate(
      &medium_runtime_, &owner_.domain, 0U, 0U, requested, &reused);
  EXPECT_EQ(allocated.outcome, NALLOC_MEDIUM_OK);
  EXPECT_EQ(allocated.reclaimed_count, 1U);
  EXPECT_EQ(reused, address);
  EXPECT_EQ(owner_.domain.arena.chunk_count, 1U);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, reused)
                .outcome,
            NALLOC_MEDIUM_OK);
}

TEST_F(MediumRuntimePlatform, RemoteFanInRacesBoundedOwnerDrain) {
  require_runtime(true);
  constexpr std::size_t run_count = 64U;
  constexpr std::size_t publisher_count = 4U;
  std::array<std::uintptr_t, run_count> addresses{};
  for (std::uintptr_t &address : addresses) {
    address = allocate(layout_.page_size * NALLOC_RUN_HEAD_MIN_PAGES);
  }

  std::atomic<std::size_t> next{0U};
  std::atomic<std::size_t> completed{0U};
  std::atomic<std::size_t> failures{0U};
  std::array<std::thread, publisher_count> publishers;
  for (std::thread &publisher : publishers) {
    publisher = std::thread([&] {
      for (;;) {
        const std::size_t index = next.fetch_add(1U, std::memory_order_relaxed);
        if (index >= addresses.size()) {
          break;
        }
        if (nalloc_medium_deallocate(&medium_runtime_, &peer_.domain,
                                     addresses[index])
                .outcome != NALLOC_MEDIUM_OK) {
          failures.fetch_add(1U, std::memory_order_relaxed);
        }
      }
      completed.fetch_add(1U, std::memory_order_release);
    });
  }

  std::size_t reclaimed = 0U;
  nalloc_medium_outcome drain_outcome = NALLOC_MEDIUM_OK;
  constexpr std::size_t attempt_limit = 100000U;
  for (std::size_t attempt = 0U;
       attempt < attempt_limit &&
       (completed.load(std::memory_order_acquire) != publisher_count ||
        reclaimed != run_count) &&
       drain_outcome == NALLOC_MEDIUM_OK;
       ++attempt) {
    const nalloc_medium_result drained =
        nalloc_medium_drain_returned(&medium_runtime_, &owner_.domain);
    drain_outcome = drained.outcome;
    reclaimed += drained.reclaimed_count;
    std::this_thread::yield();
  }
  for (std::thread &publisher : publishers) {
    publisher.join();
  }
  const nalloc_medium_result final =
      nalloc_medium_drain_returned(&medium_runtime_, &owner_.domain);
  EXPECT_EQ(drain_outcome, NALLOC_MEDIUM_OK);
  ASSERT_EQ(final.outcome, NALLOC_MEDIUM_OK);
  reclaimed += final.reclaimed_count;
  EXPECT_EQ(failures.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(reclaimed, run_count);
}

TEST_F(MediumRuntimePlatform, SlabsAndMediumRunsShareOneStableOwnerDomain) {
  require_runtime();
  std::uintptr_t small = 0U;
  ASSERT_EQ(
      nalloc_small_allocate_slow(&small_runtime_, &owner_, 64U, &small).outcome,
      NALLOC_SMALL_OK);
  const std::uintptr_t medium = allocate(65537U);
  EXPECT_EQ(owner_.domain.arena.chunk_count, 1U);

  nalloc_small_deallocate_unchecked(&owner_, &layout_, small);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, medium)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_EQ(nalloc_small_thread_close(&small_runtime_, &owner_).outcome,
            NALLOC_SMALL_OK);
}

TEST_F(MediumRuntimePlatform,
       MixedSlabAndFreshPagesCommitWithoutClaimingWholeSpanZero) {
  require_runtime();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_page_id chunk_first = acquire_empty_chunk();
  nalloc_page_id slab = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_slab_create(&owner_.domain.arena, &layout_, backend_,
                               size_class, 0U, &slab)
                .outcome,
            NALLOC_SLAB_OK);
  ASSERT_EQ(slab.value, chunk_first.value);
  const std::uintptr_t slab_payload =
      nalloc_geometry_page_address_unchecked(&layout_.geometry, slab);
  // User-visible content, not allocator bookkeeping.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  *reinterpret_cast<std::uint8_t *>(slab_payload) = UINT8_C(0xa7);
  ASSERT_TRUE(nalloc_slab_retire_empty(&owner_.domain.arena, &layout_,
                                       size_class, slab));

  constexpr std::size_t request = 65537U;
  const std::uintptr_t medium = allocate(request);
  EXPECT_EQ(medium, slab_payload);
  // Same-range commit is idempotent for the retained prefix.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(medium), UINT8_C(0xa7));
  nalloc_run_head_record *record = nullptr;
  ASSERT_TRUE(nalloc_run_plane_resolve(&layout_, slab, &record));
  nalloc_run_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(record, &snapshot));
  nalloc_run_head_fields fields{};
  ASSERT_TRUE(nalloc_run_head_fields_read(record,
                                          {snapshot.owner, snapshot.generation},
                                          NALLOC_RUN_HEAD_LIVE, &fields));
  EXPECT_EQ(fields.flags, NALLOC_RUN_HEAD_FLAG_COMMITTED);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, medium)
                .outcome,
            NALLOC_MEDIUM_OK);
}

TEST_F(MediumRuntimePlatform,
       RunPlaneCommitFailureRetainsExactUncertainLogicalRun) {
  require_runtime();
  const nalloc_page_id expected = acquire_empty_chunk();
  FailingCommitBackend failure{backend_, 0U, 0U};
  nalloc_vm_backend wrapper{};
  nalloc_medium_runtime failing = failing_runtime(&failure, &wrapper);
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x6262};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_medium_allocate(&failing, &owner_.domain, 0U, 0U, 65537U,
                                   &unchanged)
                .outcome,
            NALLOC_MEDIUM_QUARANTINED);
  EXPECT_EQ(unchanged, sentinel);
  nalloc_page_id remainder = nalloc_page_id_invalid();
  constexpr std::uint16_t failed_pages = 17U;
  ASSERT_TRUE(nalloc_page_arena_allocate_run(
      &owner_.domain.arena, &layout_, 0U,
      static_cast<std::uint16_t>(NALLOC_CHUNK_PAGES - failed_pages),
      &remainder));
  EXPECT_EQ(remainder.value, expected.value + failed_pages);
  EXPECT_TRUE(nalloc_page_arena_release_run_checked(
      &owner_.domain.arena, &layout_, remainder,
      static_cast<std::uint16_t>(NALLOC_CHUNK_PAGES - failed_pages)));
}

TEST_F(MediumRuntimePlatform, RetainedPayloadReuseSkipsCommit) {
  require_runtime();
  constexpr std::size_t requested = 65537U;
  const std::uintptr_t first = allocate(requested);
  ASSERT_EQ(
      nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, first).outcome,
      NALLOC_MEDIUM_OK);

  FailingCommitBackend counter{backend_, 0U,
                               std::numeric_limits<std::size_t>::max()};
  nalloc_vm_backend wrapper{};
  nalloc_medium_runtime counted = failing_runtime(&counter, &wrapper);
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_medium_allocate(&counted, &owner_.domain, 0U, 0U, requested,
                                   &reused)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_EQ(reused, first);
  EXPECT_EQ(counter.calls, 0U);

  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, reused);
  nalloc_run_head_record *record = nullptr;
  ASSERT_TRUE(nalloc_run_plane_resolve(&layout_, page, &record));
  nalloc_run_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(record, &snapshot));
  nalloc_run_head_fields fields{};
  ASSERT_TRUE(nalloc_run_head_fields_read(record,
                                          {snapshot.owner, snapshot.generation},
                                          NALLOC_RUN_HEAD_LIVE, &fields));
  EXPECT_EQ(fields.flags, NALLOC_RUN_HEAD_FLAG_COMMITTED);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, reused)
                .outcome,
            NALLOC_MEDIUM_OK);
}

TEST_F(MediumRuntimePlatform, PayloadCommitFailureQuarantinesExactLogicalRun) {
  require_runtime();
  const nalloc_page_id expected = acquire_empty_chunk();
  constexpr std::uint16_t failed_pages = 17U;
  nalloc_run_head_record *record = nullptr;
  ASSERT_EQ(nalloc_run_plane_prepare(&layout_, expected,
                                     owner_.domain.arena.owner, backend_,
                                     &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  nalloc_page_id warmed = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_run(&owner_.domain.arena, &layout_, 0U,
                                             failed_pages, &warmed));
  ASSERT_EQ(warmed.value, expected.value);
  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_MIXED;
  ASSERT_EQ(nalloc_page_arena_prepare_reserved_run(&owner_.domain.arena,
                                                   &layout_, backend_, warmed,
                                                   failed_pages, &state)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  ASSERT_EQ(state, NALLOC_DESCRIPTOR_SPAN_FRESH);
  ASSERT_TRUE(nalloc_page_arena_release_run_checked(
      &owner_.domain.arena, &layout_, warmed, failed_pages));
  FailingCommitBackend failure{backend_, 0U, 0U};
  nalloc_vm_backend wrapper{};
  nalloc_medium_runtime failing = failing_runtime(&failure, &wrapper);
  std::uintptr_t unchanged = std::uintptr_t{0x6363};
  EXPECT_EQ(nalloc_medium_allocate(&failing, &owner_.domain, 0U, 0U, 65537U,
                                   &unchanged)
                .outcome,
            NALLOC_MEDIUM_FAILED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x6363});
  uintptr_t descriptor_address = 0U;
  ASSERT_TRUE(nalloc_geometry_descriptor_checked(&layout_.geometry, expected,
                                                 &descriptor_address));
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  EXPECT_EQ(
      nalloc_page_descriptor_kind(
          *reinterpret_cast<nalloc_page_descriptor *>(descriptor_address)),
      NALLOC_PAGE_KIND_QUARANTINED);
  nalloc_page_id remainder = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_run(
      &owner_.domain.arena, &layout_, 0U,
      static_cast<std::uint16_t>(NALLOC_CHUNK_PAGES - failed_pages),
      &remainder));
  EXPECT_EQ(remainder.value, expected.value + failed_pages);
  EXPECT_TRUE(nalloc_page_arena_release_run_checked(
      &owner_.domain.arena, &layout_, remainder,
      static_cast<std::uint16_t>(NALLOC_CHUNK_PAGES - failed_pages)));
}

TEST_F(MediumRuntimePlatform,
       DescriptorCommitFailureRetainsExactUnpublishedRun) {
  require_runtime();
  const nalloc_page_id expected = acquire_empty_chunk();
  nalloc_run_head_record *record = nullptr;
  ASSERT_EQ(nalloc_run_plane_prepare(&layout_, expected,
                                     owner_.domain.arena.owner, backend_,
                                     &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  FailingCommitBackend failure{backend_, 0U, 1U};
  nalloc_vm_backend wrapper{};
  nalloc_medium_runtime failing = failing_runtime(&failure, &wrapper);
  std::uintptr_t unchanged = std::uintptr_t{0x6464};
  EXPECT_EQ(nalloc_medium_allocate(&failing, &owner_.domain, 0U, 0U, 65537U,
                                   &unchanged)
                .outcome,
            NALLOC_MEDIUM_QUARANTINED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x6464});
  nalloc_run_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(record, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_UNINITIALIZED);
  nalloc_page_id recycled = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_run(&owner_.domain.arena, &layout_, 0U,
                                             17U, &recycled));
  EXPECT_EQ(recycled.value, expected.value + 17U);
  EXPECT_TRUE(nalloc_page_arena_release_run_checked(&owner_.domain.arena,
                                                    &layout_, recycled, 17U));
}

TEST_F(MediumRuntimePlatform, RejectsInteriorAndDuplicatePointers) {
  require_runtime();
  const std::uintptr_t address = allocate(65537U);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain,
                                     address + layout_.page_size)
                .outcome,
            NALLOC_MEDIUM_INVALID);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);
  EXPECT_EQ(nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address)
                .outcome,
            NALLOC_MEDIUM_INVALID);
}

TEST_F(MediumRuntimePlatform, CorruptDetachedChainQuarantinesStableOwner) {
  require_runtime(true);
  const std::uintptr_t address = allocate(65537U);
  ASSERT_EQ(nalloc_medium_deallocate(&medium_runtime_, &peer_.domain, address)
                .outcome,
            NALLOC_MEDIUM_OK);

  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
  nalloc_run_head_record *record = nullptr;
  ASSERT_TRUE(nalloc_run_plane_resolve(&layout_, page, &record));
  nalloc_run_head_snapshot run_snapshot{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(record, &run_snapshot));
  ASSERT_EQ(run_snapshot.state, NALLOC_RUN_HEAD_RETURNED);
  ASSERT_TRUE(nalloc_run_head_returned_next_update(
      record, {run_snapshot.owner, run_snapshot.generation},
      nalloc_page_id_make(layout_.geometry.page_count)));

  EXPECT_EQ(
      nalloc_medium_drain_returned(&medium_runtime_, &owner_.domain).outcome,
      NALLOC_MEDIUM_QUARANTINED);
  nalloc_owner_registry_record *registry = nullptr;
  ASSERT_TRUE(nalloc_registry_plane_resolve_token(
      &layout_, owner_.domain.arena.owner, &registry));
  nalloc_owner_registry_snapshot owner_snapshot{};
  ASSERT_TRUE(nalloc_owner_registry_snapshot_read(registry, &owner_snapshot));
  EXPECT_EQ(owner_snapshot.state, NALLOC_OWNER_REGISTRY_QUARANTINED);
}

} // namespace
