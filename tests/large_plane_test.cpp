#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/large_plane.h"
#include "nalloc/internal/metadata_commit.h"

namespace {

constexpr std::size_t page_size = 4096U;
constexpr std::uint32_t anchor_page = NALLOC_CHUNK_PAGES;

struct LargePlaneStorage {
  alignas(page_size) std::array<std::byte, page_size> root{};
  alignas(page_size) std::array<std::byte, page_size> commit_state{};
  alignas(page_size) std::array<std::byte, page_size> head_state{};
  alignas(page_size) std::array<std::byte, page_size> heads{};
};

struct LargePlaneVm {
  std::atomic<unsigned int> commit_calls{0U};
  std::atomic<unsigned int> decommit_calls{0U};
  unsigned int failed_commit_call{};
  std::uintptr_t blocked_address{};
  std::atomic<bool> blocked_entered{false};
  std::atomic<bool> blocked_release{false};
};

nalloc_vm_status large_plane_query(void *, nalloc_vm_info *info) {
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status large_plane_unsupported_reserve(void *, std::size_t,
                                                 std::size_t,
                                                 nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status large_plane_commit(void *context, std::uintptr_t address,
                                    std::size_t bytes) {
  auto &vm = *static_cast<LargePlaneVm *>(context);
  if (address == 0U || address % page_size != 0U || bytes != page_size) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const unsigned int call =
      vm.commit_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  if (address == vm.blocked_address) {
    vm.blocked_entered.store(true, std::memory_order_release);
    while (!vm.blocked_release.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
  }
  return call == vm.failed_commit_call ? NALLOC_VM_OUT_OF_MEMORY : NALLOC_VM_OK;
}

nalloc_vm_status large_plane_decommit(void *context, std::uintptr_t address,
                                      std::size_t bytes) {
  auto &vm = *static_cast<LargePlaneVm *>(context);
  vm.decommit_calls.fetch_add(1U, std::memory_order_relaxed);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status large_plane_unsupported_range(void *, std::uintptr_t,
                                               std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status large_plane_unsupported_protect(void *, std::uintptr_t,
                                                 std::size_t,
                                                 nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status large_plane_unsupported_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend large_plane_backend(LargePlaneVm &vm) {
  return {&vm,
          large_plane_query,
          large_plane_unsupported_reserve,
          large_plane_commit,
          large_plane_decommit,
          large_plane_unsupported_range,
          large_plane_unsupported_protect,
          large_plane_unsupported_release,
          nalloc_vm_unsupported_huge_page};
}

nalloc_geometry_layout large_plane_layout(LargePlaneStorage &storage) {
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.geometry.page_shift = NALLOC_LARGE_ZONE_PAGE_SHIFT;
  layout.geometry.page_count = 2U * NALLOC_CHUNK_PAGES;
  layout.geometry.chunk_count = 2U;
  layout.ordinary_chunk_count = 1U;
  layout.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE] = std::uintptr_t{0x10000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] = std::uintptr_t{0x20000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = std::uintptr_t{0x30000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = page_size;
  const std::uintptr_t head_address =
      reinterpret_cast<std::uintptr_t>(storage.heads.data());
  layout.bases[NALLOC_GEOMETRY_REGION_PAGE_RANGE] =
      head_address -
      (std::uintptr_t{anchor_page} * NALLOC_GEOMETRY_PAGE_RANGE_RECORD_BYTES);
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_PAGE_RANGE] =
      layout.geometry.page_count * NALLOC_GEOMETRY_PAGE_RANGE_RECORD_BYTES;
  layout.bases[NALLOC_GEOMETRY_REGION_PAGE_RANGE_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.head_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_PAGE_RANGE_COMMIT_STATE] =
      page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
      reinterpret_cast<std::uintptr_t>(storage.root.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = page_size;
  return layout;
}

void initialize_root(LargePlaneStorage &storage) {
  ASSERT_TRUE(nalloc_metadata_commit_array_initialize(
      reinterpret_cast<nalloc_metadata_commit_record *>(storage.root.data()),
      storage.root.size() / NALLOC_METADATA_COMMIT_RECORD_BYTES));
}

TEST(LargePlane, LazilyInitializesLargeHeadsInTheSharedShadow) {
  LargePlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = large_plane_layout(storage);
  LargePlaneVm vm;
  const nalloc_vm_backend backend = large_plane_backend(vm);
  nalloc_large_head_record *record = nullptr;

  EXPECT_FALSE(nalloc_large_plane_resolve(
      &layout, nalloc_page_id_make(anchor_page), &record));
  ASSERT_EQ(
      nalloc_large_plane_prepare(&layout, nalloc_page_id_make(anchor_page),
                                 nalloc_owner_token_make(1U), &backend, &record)
          .outcome,
      NALLOC_METADATA_TRANSACTION_READY);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(record),
            reinterpret_cast<std::uintptr_t>(storage.heads.data()));
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 3U);
  EXPECT_TRUE(nalloc_large_head_atomic_is_lock_free(record));
  nalloc_large_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_large_head_snapshot_read(record, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_LARGE_HEAD_UNINITIALIZED);
}

TEST(LargePlane, QuarantinesEachFailedCommitLevelWithoutPublishingOutput) {
  for (unsigned int failed_call = 1U; failed_call <= 3U; ++failed_call) {
    LargePlaneStorage storage;
    initialize_root(storage);
    nalloc_geometry_layout layout = large_plane_layout(storage);
    LargePlaneVm vm;
    vm.failed_commit_call = failed_call;
    const nalloc_vm_backend backend = large_plane_backend(vm);
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    auto *const unchanged = reinterpret_cast<nalloc_large_head_record *>(1U);
    nalloc_large_head_record *record = unchanged;
    const nalloc_metadata_transaction_result result =
        nalloc_large_plane_prepare(&layout, nalloc_page_id_make(anchor_page),
                                   nalloc_owner_token_make(2U), &backend,
                                   &record);
    EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
    EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
    EXPECT_EQ(record, unchanged);
    EXPECT_FALSE(nalloc_large_plane_resolve(
        &layout, nalloc_page_id_make(anchor_page), &record));
  }
}

TEST(LargePlane, StalledFirstTouchIsSkippedWithoutWaitingOrExtraVmWork) {
  LargePlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = large_plane_layout(storage);
  LargePlaneVm vm;
  vm.blocked_address =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  const nalloc_vm_backend backend = large_plane_backend(vm);
  nalloc_metadata_transaction_result owner_result{};
  nalloc_large_head_record *owner_record = nullptr;
  std::thread owner([&] {
    owner_result = nalloc_large_plane_prepare(
        &layout, nalloc_page_id_make(anchor_page), nalloc_owner_token_make(3U),
        &backend, &owner_record);
  });
  while (!vm.blocked_entered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  nalloc_large_head_record *contender_record = nullptr;
  const nalloc_metadata_transaction_result skipped = nalloc_large_plane_prepare(
      &layout, nalloc_page_id_make(anchor_page), nalloc_owner_token_make(4U),
      &backend, &contender_record);
  EXPECT_EQ(skipped.outcome, NALLOC_METADATA_TRANSACTION_SKIPPED);
  EXPECT_EQ(contender_record, nullptr);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 1U);

  vm.blocked_release.store(true, std::memory_order_release);
  owner.join();
  EXPECT_EQ(owner_result.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_NE(owner_record, nullptr);
}

TEST(LargePlane, RejectsOrdinaryInteriorAndUnsupportedGeometry) {
  LargePlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = large_plane_layout(storage);
  LargePlaneVm vm;
  const nalloc_vm_backend backend = large_plane_backend(vm);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  auto *const unchanged = reinterpret_cast<nalloc_large_head_record *>(1U);
  nalloc_large_head_record *record = unchanged;
  EXPECT_EQ(nalloc_large_plane_prepare(&layout, nalloc_page_id_make(0U),
                                       nalloc_owner_token_make(3U), &backend,
                                       &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(
      nalloc_large_plane_prepare(&layout, nalloc_page_id_make(anchor_page + 1U),
                                 nalloc_owner_token_make(3U), &backend, &record)
          .outcome,
      NALLOC_METADATA_TRANSACTION_INVALID);
  layout.page_size = 65536U;
  EXPECT_EQ(
      nalloc_large_plane_prepare(&layout, nalloc_page_id_make(anchor_page),
                                 nalloc_owner_token_make(3U), &backend, &record)
          .outcome,
      NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(record, unchanged);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 0U);
}

} // namespace
