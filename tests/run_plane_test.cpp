#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/run_plane.h"

namespace {

constexpr std::size_t page_size = 4096U;

struct RunPlaneStorage {
  alignas(page_size) std::array<std::byte, page_size> root{};
  alignas(page_size) std::array<std::byte, page_size> commit_state{};
  alignas(page_size) std::array<std::byte, page_size> run_state{};
  alignas(page_size) std::array<std::byte, 5U * page_size> run{};
};

struct RunPlaneVm {
  std::atomic<unsigned int> commit_calls{0U};
  std::atomic<unsigned int> decommit_calls{0U};
  unsigned int failed_commit_call{};
  std::uintptr_t blocked_address{};
  std::atomic<bool> blocked_entered{false};
  std::atomic<bool> blocked_release{false};
};

nalloc_vm_status run_plane_query(void *, nalloc_vm_info *info) {
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status run_plane_reserve(void *, std::size_t, std::size_t,
                                   nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status run_plane_commit(void *context, std::uintptr_t address,
                                  std::size_t bytes) {
  auto &vm = *static_cast<RunPlaneVm *>(context);
  if (bytes != page_size || address % page_size != 0U) {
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

nalloc_vm_status run_plane_decommit(void *context, std::uintptr_t address,
                                    std::size_t bytes) {
  auto &vm = *static_cast<RunPlaneVm *>(context);
  vm.decommit_calls.fetch_add(1U, std::memory_order_relaxed);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status run_plane_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status run_plane_protect(void *, std::uintptr_t, std::size_t,
                                   nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status run_plane_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend run_plane_backend(RunPlaneVm &vm) {
  return {&vm,
          run_plane_query,
          run_plane_reserve,
          run_plane_commit,
          run_plane_decommit,
          run_plane_range,
          run_plane_protect,
          run_plane_release,
          nalloc_vm_unsupported_huge_page};
}

nalloc_geometry_layout run_plane_layout(RunPlaneStorage &storage) {
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.geometry.page_count = static_cast<std::uint32_t>(
      storage.run.size() / NALLOC_GEOMETRY_RUN_RECORD_BYTES);
  layout.geometry.chunk_count = 2U;
  layout.ordinary_chunk_count = 1U;
  layout.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE] = std::uintptr_t{0x10000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] = std::uintptr_t{0x20000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = std::uintptr_t{0x30000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_RUN] =
      reinterpret_cast<std::uintptr_t>(storage.run.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN] = storage.run.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      storage.commit_state.size();
  layout.bases[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.run_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE] =
      storage.run_state.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
      reinterpret_cast<std::uintptr_t>(storage.root.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = storage.root.size();
  return layout;
}

void initialize_root(RunPlaneStorage &storage) {
  ASSERT_TRUE(nalloc_metadata_commit_array_initialize(
      reinterpret_cast<nalloc_metadata_commit_record *>(storage.root.data()),
      storage.root.size() / NALLOC_METADATA_COMMIT_RECORD_BYTES));
}

nalloc_metadata_commit_state commit_state_at(std::uintptr_t address) {
  nalloc_metadata_commit_snapshot snapshot{};
  EXPECT_TRUE(nalloc_metadata_commit_snapshot_read(
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      reinterpret_cast<nalloc_metadata_commit_record *>(address), &snapshot));
  return snapshot.state;
}

TEST(RunPlane, LazilyPreparesThreeLevelsAndResolvesExactRecords) {
  RunPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = run_plane_layout(storage);
  RunPlaneVm vm;
  const nalloc_vm_backend backend = run_plane_backend(vm);
  nalloc_run_head_record *record = nullptr;

  EXPECT_FALSE(
      nalloc_run_plane_resolve(&layout, nalloc_page_id_make(0U), &record));
  ASSERT_EQ(nalloc_run_plane_prepare(&layout, nalloc_page_id_make(0U),
                                     nalloc_owner_token_make(1U), &backend,
                                     &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 3U);
  nalloc_run_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(record, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_UNINITIALIZED);

  nalloc_run_head_record *last = nullptr;
  ASSERT_TRUE(
      nalloc_run_plane_resolve(&layout, nalloc_page_id_make(127U), &last));
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(last),
            reinterpret_cast<std::uintptr_t>(record) +
                127U * NALLOC_RUN_HEAD_RECORD_BYTES);
  ASSERT_TRUE(nalloc_run_head_snapshot_read(last, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_UNINITIALIZED);

  nalloc_run_head_record *second_page = nullptr;
  ASSERT_EQ(nalloc_run_plane_prepare(&layout, nalloc_page_id_make(128U),
                                     nalloc_owner_token_make(2U), &backend,
                                     &second_page)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 4U);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(second_page),
            reinterpret_cast<std::uintptr_t>(record) +
                128U * NALLOC_RUN_HEAD_RECORD_BYTES);
}

TEST(RunPlane, FailureAtEachLevelQuarantinesOnlyItsExactCommitUnit) {
  for (unsigned int failed_call = 1U; failed_call <= 3U; ++failed_call) {
    RunPlaneStorage storage;
    initialize_root(storage);
    nalloc_geometry_layout layout = run_plane_layout(storage);
    RunPlaneVm vm;
    vm.failed_commit_call = failed_call;
    const nalloc_vm_backend backend = run_plane_backend(vm);
    nalloc_geometry_run_commit_location location{};
    ASSERT_TRUE(nalloc_geometry_layout_run_commit_location_checked(
        &layout, nalloc_page_id_make(0U), &location));
    auto *const unchanged = reinterpret_cast<nalloc_run_head_record *>(
        storage.run.data() + NALLOC_RUN_HEAD_RECORD_BYTES);
    nalloc_run_head_record *record = unchanged;
    const nalloc_metadata_transaction_result result = nalloc_run_plane_prepare(
        &layout, nalloc_page_id_make(0U), nalloc_owner_token_make(3U), &backend,
        &record);
    EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
    EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
    EXPECT_EQ(record, unchanged);
    const std::uintptr_t failed_record = failed_call == 1U ? location.top_record
                                         : failed_call == 2U
                                             ? location.root_record
                                             : location.state_record;
    EXPECT_EQ(commit_state_at(failed_record), NALLOC_METADATA_QUARANTINED);
    EXPECT_FALSE(
        nalloc_run_plane_resolve(&layout, nalloc_page_id_make(0U), &record));
  }
}

TEST(RunPlane, StalledFirstTouchIsSkippedWithoutWaitingOrExtraVmWork) {
  RunPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = run_plane_layout(storage);
  RunPlaneVm vm;
  vm.blocked_address =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  const nalloc_vm_backend backend = run_plane_backend(vm);
  nalloc_metadata_transaction_result owner_result{};
  nalloc_run_head_record *owner_record = nullptr;
  std::thread owner([&] {
    owner_result = nalloc_run_plane_prepare(&layout, nalloc_page_id_make(0U),
                                            nalloc_owner_token_make(4U),
                                            &backend, &owner_record);
  });
  while (!vm.blocked_entered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  nalloc_run_head_record *other_record = nullptr;
  const nalloc_metadata_transaction_result skipped = nalloc_run_plane_prepare(
      &layout, nalloc_page_id_make(1U), nalloc_owner_token_make(5U), &backend,
      &other_record);
  EXPECT_EQ(skipped.outcome, NALLOC_METADATA_TRANSACTION_SKIPPED);
  EXPECT_EQ(other_record, nullptr);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 1U);

  vm.blocked_release.store(true, std::memory_order_release);
  owner.join();
  EXPECT_EQ(owner_result.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_NE(owner_record, nullptr);
}

TEST(RunPlane, RejectsInvalidRequestsAndPreservesOutputs) {
  RunPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = run_plane_layout(storage);
  RunPlaneVm vm;
  const nalloc_vm_backend backend = run_plane_backend(vm);
  auto *const unchanged = reinterpret_cast<nalloc_run_head_record *>(
      storage.run.data() + NALLOC_RUN_HEAD_RECORD_BYTES);
  nalloc_run_head_record *record = unchanged;
  EXPECT_EQ(nalloc_run_plane_prepare(
                &layout, nalloc_page_id_make(layout.geometry.page_count),
                nalloc_owner_token_make(6U), &backend, &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(record, unchanged);
  EXPECT_EQ(nalloc_run_plane_prepare(nullptr, nalloc_page_id_make(0U),
                                     nalloc_owner_token_make(6U), &backend,
                                     &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_FALSE(
      nalloc_run_plane_resolve(nullptr, nalloc_page_id_make(0U), &record));
  EXPECT_FALSE(nalloc_run_plane_resolve(
      &layout, nalloc_page_id_make(layout.geometry.page_count), &record));
  EXPECT_EQ(record, unchanged);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 0U);

  EXPECT_EQ(
      nalloc_run_plane_prepare(&layout, nalloc_page_id_make(NALLOC_CHUNK_PAGES),
                               nalloc_owner_token_make(6U), &backend, &record)
          .outcome,
      NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_FALSE(nalloc_run_plane_resolve(
      &layout, nalloc_page_id_make(NALLOC_CHUNK_PAGES), &record));
  EXPECT_EQ(record, unchanged);
}

} // namespace
