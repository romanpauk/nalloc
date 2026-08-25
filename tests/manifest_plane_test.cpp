#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/manifest_plane.h"

namespace {

constexpr std::size_t page_size = 4096U;

struct ManifestPlaneStorage {
  alignas(page_size) std::array<std::byte, page_size> root{};
  alignas(page_size) std::array<std::byte, page_size> commit_state{};
  alignas(page_size) std::array<std::byte, 2U * page_size> manifests{};
};

struct ManifestPlaneVm {
  std::atomic<unsigned int> commit_calls{0U};
  std::atomic<unsigned int> decommit_calls{0U};
  unsigned int failed_commit_call{};
  std::uintptr_t blocked_address{};
  std::atomic<bool> blocked_entered{false};
  std::atomic<bool> blocked_release{false};
};

nalloc_vm_status manifest_plane_query(void *, nalloc_vm_info *info) {
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status manifest_plane_reserve(void *, std::size_t, std::size_t,
                                        nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status manifest_plane_commit(void *context, std::uintptr_t address,
                                       std::size_t bytes) {
  auto &vm = *static_cast<ManifestPlaneVm *>(context);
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

nalloc_vm_status manifest_plane_decommit(void *context, std::uintptr_t address,
                                         std::size_t bytes) {
  auto &vm = *static_cast<ManifestPlaneVm *>(context);
  vm.decommit_calls.fetch_add(1U, std::memory_order_relaxed);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status manifest_plane_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status manifest_plane_protect(void *, std::uintptr_t, std::size_t,
                                        nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status manifest_plane_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend manifest_plane_backend(ManifestPlaneVm &vm) {
  return {&vm,
          manifest_plane_query,
          manifest_plane_reserve,
          manifest_plane_commit,
          manifest_plane_decommit,
          manifest_plane_range,
          manifest_plane_protect,
          manifest_plane_release,
          nalloc_vm_unsupported_huge_page};
}

nalloc_geometry_layout manifest_plane_layout(ManifestPlaneStorage &storage) {
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.geometry.page_count = NALLOC_CHUNK_PAGES;
  layout.geometry.chunk_count = 1U;
  layout.bases[NALLOC_GEOMETRY_REGION_MANIFEST] =
      reinterpret_cast<std::uintptr_t>(storage.manifests.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST] =
      storage.manifests.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      storage.commit_state.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
      reinterpret_cast<std::uintptr_t>(storage.root.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = storage.root.size();
  return layout;
}

void initialize_root(ManifestPlaneStorage &storage) {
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

TEST(ManifestPlane, LazilyPreparesTwoLevelsAndResolvesExactRecords) {
  ManifestPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = manifest_plane_layout(storage);
  ManifestPlaneVm vm;
  const nalloc_vm_backend backend = manifest_plane_backend(vm);
  nalloc_owned_chunk_manifest *manifest = nullptr;

  EXPECT_FALSE(nalloc_manifest_plane_resolve(&layout, 0U, &manifest));
  ASSERT_EQ(nalloc_manifest_plane_prepare(
                &layout, 0U, nalloc_owner_token_make(1U), &backend, &manifest)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  ASSERT_NE(manifest, nullptr);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 2U);
  EXPECT_TRUE(nalloc_owned_chunk_manifest_is_canonical(manifest, &layout));

  nalloc_owned_chunk_manifest *last = nullptr;
  ASSERT_TRUE(nalloc_manifest_plane_resolve(&layout, 63U, &last));
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(last),
            reinterpret_cast<std::uintptr_t>(manifest) +
                63U * NALLOC_OWNED_CHUNK_MANIFEST_BYTES);
  EXPECT_TRUE(nalloc_owned_chunk_manifest_is_canonical(last, &layout));

  nalloc_owned_chunk_manifest *second_page = nullptr;
  ASSERT_EQ(nalloc_manifest_plane_prepare(&layout, 64U,
                                          nalloc_owner_token_make(2U), &backend,
                                          &second_page)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 3U);
}

TEST(ManifestPlane, FailureAtEachLevelQuarantinesOnlyItsExactCommitUnit) {
  for (unsigned int failed_call = 1U; failed_call <= 2U; ++failed_call) {
    ManifestPlaneStorage storage;
    initialize_root(storage);
    nalloc_geometry_layout layout = manifest_plane_layout(storage);
    ManifestPlaneVm vm;
    vm.failed_commit_call = failed_call;
    const nalloc_vm_backend backend = manifest_plane_backend(vm);
    uintptr_t address = 0U;
    ASSERT_TRUE(
        nalloc_geometry_layout_manifest_record_checked(&layout, 0U, &address));
    nalloc_geometry_commit_location location{};
    ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
        &layout, NALLOC_GEOMETRY_REGION_MANIFEST, address, &location));
    auto *const unchanged = reinterpret_cast<nalloc_owned_chunk_manifest *>(
        storage.manifests.data() + NALLOC_OWNED_CHUNK_MANIFEST_BYTES);
    nalloc_owned_chunk_manifest *manifest = unchanged;
    const nalloc_metadata_transaction_result result =
        nalloc_manifest_plane_prepare(&layout, 0U, nalloc_owner_token_make(3U),
                                      &backend, &manifest);
    EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
    EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
    EXPECT_EQ(manifest, unchanged);
    EXPECT_EQ(commit_state_at(failed_call == 1U ? location.root_record
                                                : location.state_record),
              NALLOC_METADATA_QUARANTINED);
    EXPECT_FALSE(nalloc_manifest_plane_resolve(&layout, 0U, &manifest));
  }
}

TEST(ManifestPlane, StalledFirstTouchIsSkippedWithoutWaitingOrExtraVmWork) {
  ManifestPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = manifest_plane_layout(storage);
  ManifestPlaneVm vm;
  vm.blocked_address =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  const nalloc_vm_backend backend = manifest_plane_backend(vm);
  nalloc_metadata_transaction_result owner_result{};
  nalloc_owned_chunk_manifest *owner_manifest = nullptr;
  std::thread owner([&] {
    owner_result = nalloc_manifest_plane_prepare(
        &layout, 0U, nalloc_owner_token_make(4U), &backend, &owner_manifest);
  });
  while (!vm.blocked_entered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  nalloc_owned_chunk_manifest *other_manifest = nullptr;
  const nalloc_metadata_transaction_result skipped =
      nalloc_manifest_plane_prepare(&layout, 1U, nalloc_owner_token_make(5U),
                                    &backend, &other_manifest);
  EXPECT_EQ(skipped.outcome, NALLOC_METADATA_TRANSACTION_SKIPPED);
  EXPECT_EQ(other_manifest, nullptr);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 1U);

  vm.blocked_release.store(true, std::memory_order_release);
  owner.join();
  EXPECT_EQ(owner_result.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_NE(owner_manifest, nullptr);
}

TEST(ManifestPlane, RejectsInvalidRequestsAndPreservesOutputs) {
  ManifestPlaneStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = manifest_plane_layout(storage);
  ManifestPlaneVm vm;
  const nalloc_vm_backend backend = manifest_plane_backend(vm);
  auto *const unchanged = reinterpret_cast<nalloc_owned_chunk_manifest *>(
      storage.manifests.data() + NALLOC_OWNED_CHUNK_MANIFEST_BYTES);
  nalloc_owned_chunk_manifest *manifest = unchanged;
  EXPECT_EQ(nalloc_manifest_plane_prepare(
                &layout, NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT,
                nalloc_owner_token_make(6U), &backend, &manifest)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(manifest, unchanged);
  EXPECT_EQ(nalloc_manifest_plane_prepare(
                nullptr, 0U, nalloc_owner_token_make(6U), &backend, &manifest)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_FALSE(nalloc_manifest_plane_resolve(nullptr, 0U, &manifest));
  EXPECT_FALSE(nalloc_manifest_plane_resolve(
      &layout, NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT, &manifest));
  EXPECT_EQ(manifest, unchanged);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 0U);
}

} // namespace
