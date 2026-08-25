#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/registry_plane.h"

namespace {

constexpr std::size_t page_size = 4096U;

struct RegistryPlaneStorage {
  alignas(page_size) std::array<std::byte, page_size> root{};
  alignas(page_size) std::array<std::byte, page_size> commit_state{};
  alignas(page_size) std::array<std::byte, 2U * page_size> records{};
};

struct RegistryPlaneVm {
  std::atomic<unsigned int> commit_calls{0U};
  std::atomic<unsigned int> decommit_calls{0U};
  unsigned int failed_commit_call{};
  std::uintptr_t blocked_address{};
  std::atomic<bool> blocked_entered{false};
  std::atomic<bool> blocked_release{false};
};

nalloc_vm_status registry_plane_query(void *, nalloc_vm_info *info) {
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status registry_plane_reserve(void *, std::size_t, std::size_t,
                                        nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status registry_plane_commit(void *context, std::uintptr_t address,
                                       std::size_t bytes) {
  auto &vm = *static_cast<RegistryPlaneVm *>(context);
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

nalloc_vm_status registry_plane_decommit(void *context, std::uintptr_t address,
                                         std::size_t bytes) {
  auto &vm = *static_cast<RegistryPlaneVm *>(context);
  vm.decommit_calls.fetch_add(1U, std::memory_order_relaxed);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status registry_plane_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status registry_plane_protect(void *, std::uintptr_t, std::size_t,
                                        nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status registry_plane_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend registry_plane_backend(RegistryPlaneVm &vm) {
  return {&vm,
          registry_plane_query,
          registry_plane_reserve,
          registry_plane_commit,
          registry_plane_decommit,
          registry_plane_range,
          registry_plane_protect,
          registry_plane_release,
          nalloc_vm_unsupported_huge_page};
}

nalloc_geometry_layout registry_plane_layout(RegistryPlaneStorage &storage) {
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.geometry.page_count = NALLOC_CHUNK_PAGES;
  layout.geometry.chunk_count = 1U;
  layout.bases[NALLOC_GEOMETRY_REGION_REGISTRY] =
      reinterpret_cast<std::uintptr_t>(storage.records.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY] = storage.records.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      storage.commit_state.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
      reinterpret_cast<std::uintptr_t>(storage.root.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = storage.root.size();
  return layout;
}

void initialize_root(RegistryPlaneStorage &storage) {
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

TEST(RegistryPlane, LazilyPreparesAndResolvesExactRecordsAndTokens) {
  RegistryPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = registry_plane_layout(storage);
  RegistryPlaneVm vm;
  const nalloc_vm_backend backend = registry_plane_backend(vm);
  nalloc_owner_registry_record *record = nullptr;

  EXPECT_FALSE(nalloc_registry_plane_resolve(&layout, 0U, &record));
  ASSERT_EQ(nalloc_registry_plane_prepare(
                &layout, 0U, nalloc_owner_token_make(1U), &backend, &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 2U);
  EXPECT_TRUE(nalloc_owner_registry_is_canonical(record));
  EXPECT_TRUE(nalloc_owner_registry_atomics_are_lock_free(record));

  nalloc_owner_registry_record *last = nullptr;
  ASSERT_TRUE(nalloc_registry_plane_resolve(&layout, 63U, &last));
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(last),
            reinterpret_cast<std::uintptr_t>(record) +
                63U * NALLOC_OWNER_REGISTRY_RECORD_BYTES);
  EXPECT_TRUE(nalloc_owner_registry_is_canonical(last));

  nalloc_owner_token token = nalloc_owner_token_invalid();
  ASSERT_EQ(nalloc_owner_registry_activate(last, 63U, &token),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_owner_registry_record *from_token = nullptr;
  ASSERT_TRUE(nalloc_registry_plane_resolve_token(&layout, token, &from_token));
  EXPECT_EQ(from_token, last);

  nalloc_owner_registry_record *second_page = nullptr;
  ASSERT_EQ(nalloc_registry_plane_prepare(&layout, 64U,
                                          nalloc_owner_token_make(2U), &backend,
                                          &second_page)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 3U);
}

TEST(RegistryPlane, FailureAtEachLevelQuarantinesOnlyItsExactCommitUnit) {
  for (unsigned int failed_call = 1U; failed_call <= 2U; ++failed_call) {
    RegistryPlaneStorage storage;
    initialize_root(storage);
    nalloc_geometry_layout layout = registry_plane_layout(storage);
    RegistryPlaneVm vm;
    vm.failed_commit_call = failed_call;
    const nalloc_vm_backend backend = registry_plane_backend(vm);
    std::uintptr_t address = 0U;
    ASSERT_TRUE(
        nalloc_geometry_layout_registry_record_checked(&layout, 0U, &address));
    nalloc_geometry_commit_location location{};
    ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
        &layout, NALLOC_GEOMETRY_REGION_REGISTRY, address, &location));
    auto *const unchanged = reinterpret_cast<nalloc_owner_registry_record *>(
        storage.records.data() + NALLOC_OWNER_REGISTRY_RECORD_BYTES);
    nalloc_owner_registry_record *record = unchanged;
    const nalloc_metadata_transaction_result result =
        nalloc_registry_plane_prepare(&layout, 0U, nalloc_owner_token_make(3U),
                                      &backend, &record);
    EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
    EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
    EXPECT_EQ(record, unchanged);
    EXPECT_EQ(commit_state_at(failed_call == 1U ? location.root_record
                                                : location.state_record),
              NALLOC_METADATA_QUARANTINED);
    EXPECT_FALSE(nalloc_registry_plane_resolve(&layout, 0U, &record));
  }
}

TEST(RegistryPlane, StalledFirstTouchIsSkippedWithoutWaitingOrExtraVmWork) {
  RegistryPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = registry_plane_layout(storage);
  RegistryPlaneVm vm;
  vm.blocked_address =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  const nalloc_vm_backend backend = registry_plane_backend(vm);
  nalloc_metadata_transaction_result owner_result{};
  nalloc_owner_registry_record *owner_record = nullptr;
  std::thread owner([&] {
    owner_result = nalloc_registry_plane_prepare(
        &layout, 0U, nalloc_owner_token_make(4U), &backend, &owner_record);
  });
  while (!vm.blocked_entered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  nalloc_owner_registry_record *other_record = nullptr;
  const nalloc_metadata_transaction_result skipped =
      nalloc_registry_plane_prepare(&layout, 1U, nalloc_owner_token_make(5U),
                                    &backend, &other_record);
  EXPECT_EQ(skipped.outcome, NALLOC_METADATA_TRANSACTION_SKIPPED);
  EXPECT_EQ(other_record, nullptr);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 1U);

  vm.blocked_release.store(true, std::memory_order_release);
  owner.join();
  EXPECT_EQ(owner_result.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_NE(owner_record, nullptr);
}

TEST(RegistryPlane, RejectsInvalidRequestsAndPreservesOutputs) {
  RegistryPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = registry_plane_layout(storage);
  RegistryPlaneVm vm;
  const nalloc_vm_backend backend = registry_plane_backend(vm);
  auto *const unchanged = reinterpret_cast<nalloc_owner_registry_record *>(
      storage.records.data() + NALLOC_OWNER_REGISTRY_RECORD_BYTES);
  nalloc_owner_registry_record *record = unchanged;
  EXPECT_EQ(nalloc_registry_plane_prepare(
                &layout, NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT,
                nalloc_owner_token_make(6U), &backend, &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(record, unchanged);
  EXPECT_EQ(nalloc_registry_plane_prepare(
                nullptr, 0U, nalloc_owner_token_make(6U), &backend, &record)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_FALSE(nalloc_registry_plane_resolve(nullptr, 0U, &record));
  EXPECT_FALSE(nalloc_registry_plane_resolve(
      &layout, NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT, &record));
  EXPECT_FALSE(nalloc_registry_plane_resolve_token(
      &layout, nalloc_owner_token_invalid(), &record));
  EXPECT_EQ(record, unchanged);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 0U);
}

} // namespace
