#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/metadata_transaction.h"
#include "test-support/metadata_commit_records.h"

namespace {

struct TransactionFakeVm {
  static constexpr std::size_t page_size = 4096U;

  std::atomic<unsigned int> commit_calls{0U};
  std::atomic<unsigned int> decommit_calls{0U};
  unsigned int failed_commit_call{};
  unsigned int failed_decommit_call{};
  std::uintptr_t blocked_address{};
  std::atomic<bool> blocked_entered{false};
  std::atomic<bool> blocked_release{false};
};

nalloc_vm_status transaction_fake_query(void *, nalloc_vm_info *info) {
  *info = {TransactionFakeVm::page_size, TransactionFakeVm::page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status transaction_fake_reserve(void *, std::size_t, std::size_t,
                                          nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status transaction_fake_commit(void *context, std::uintptr_t address,
                                         std::size_t bytes) {
  auto &fake = *static_cast<TransactionFakeVm *>(context);
  if (bytes != fake.page_size || address % fake.page_size != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const unsigned int call =
      fake.commit_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  if (address == fake.blocked_address) {
    fake.blocked_entered.store(true, std::memory_order_release);
    while (!fake.blocked_release.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
  }
  return call == fake.failed_commit_call ? NALLOC_VM_OUT_OF_MEMORY
                                         : NALLOC_VM_OK;
}

nalloc_vm_status transaction_fake_decommit(void *context,
                                           std::uintptr_t address,
                                           std::size_t bytes) {
  auto &fake = *static_cast<TransactionFakeVm *>(context);
  if (bytes != fake.page_size || address % fake.page_size != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const unsigned int call =
      fake.decommit_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  if (call == fake.failed_decommit_call) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status transaction_fake_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status transaction_fake_protect(void *, std::uintptr_t, std::size_t,
                                          nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status transaction_fake_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend transaction_backend(TransactionFakeVm &fake) {
  return {&fake,
          transaction_fake_query,
          transaction_fake_reserve,
          transaction_fake_commit,
          transaction_fake_decommit,
          transaction_fake_range,
          transaction_fake_protect,
          transaction_fake_release,
          nalloc_vm_unsupported_huge_page};
}

struct Initializer {
  unsigned int calls{};
  unsigned int failed_call{};
  std::byte value{std::byte{0x5a}};
};

nalloc_vm_status initialize_page(void *context, std::uintptr_t address,
                                 std::size_t bytes) {
  auto &initializer = *static_cast<Initializer *>(context);
  ++initializer.calls;
  if (initializer.calls == initializer.failed_call) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address),
              std::to_integer<int>(initializer.value), bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status initialize_lifecycle_page(void *, std::uintptr_t address,
                                           std::size_t bytes) {
  if (bytes % NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  return nalloc_chunk_lifecycle_array_initialize(
             // NOLINTNEXTLINE(performance-no-int-to-ptr)
             reinterpret_cast<nalloc_chunk_lifecycle_record *>(address),
             bytes / NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES)
             ? NALLOC_VM_OK
             : NALLOC_VM_UNSUPPORTED;
}

nalloc_metadata_commit_record *reset_record(std::uint32_t index) {
  EXPECT_TRUE(nalloc_test_metadata_commit_record_reset(index));
  return nalloc_test_metadata_commit_record(index);
}

nalloc_metadata_commit_snapshot
snapshot_of(nalloc_metadata_commit_record *record) {
  nalloc_metadata_commit_snapshot snapshot{};
  EXPECT_TRUE(nalloc_metadata_commit_snapshot_read(record, &snapshot));
  return snapshot;
}

TEST(MetadataTransaction, CommitsInitializesPublishesAndThenObservesReady) {
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size>
          page{};
  TransactionFakeVm fake;
  const nalloc_vm_backend backend = transaction_backend(fake);
  nalloc_metadata_commit_record *const record = reset_record(32U);
  Initializer initializer;

  const nalloc_metadata_transaction_result first =
      nalloc_metadata_transaction_execute(
          record, nalloc_owner_token_make(1U), &backend,
          reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
          initialize_page, &initializer);
  EXPECT_EQ(first.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(first.operation_status, NALLOC_VM_OK);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(initializer.calls, 1U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_COMMITTED);
  EXPECT_EQ(page.front(), initializer.value);
  EXPECT_EQ(page.back(), initializer.value);

  const nalloc_metadata_transaction_result second =
      nalloc_metadata_transaction_execute(
          record, nalloc_owner_token_make(2U), &backend,
          reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
          initialize_page, &initializer);
  EXPECT_EQ(second.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(initializer.calls, 1U);
}

TEST(MetadataTransaction, SkipsACommitOwnedByAnotherThreadWithoutVmWork) {
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size>
          page{};
  TransactionFakeVm fake;
  const nalloc_vm_backend backend = transaction_backend(fake);
  nalloc_metadata_commit_record *const record = reset_record(33U);
  nalloc_metadata_commit_stamp owner_stamp{};
  ASSERT_EQ(nalloc_metadata_commit_try_begin(
                record, nalloc_owner_token_make(3U), &owner_stamp),
            NALLOC_METADATA_COMMIT_ACQUIRED);
  Initializer initializer;
  const nalloc_metadata_transaction_result result =
      nalloc_metadata_transaction_execute(
          record, nalloc_owner_token_make(4U), &backend,
          reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
          initialize_page, &initializer);
  EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_SKIPPED);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(initializer.calls, 0U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_COMMITTING);
}

TEST(MetadataTransaction, QuarantinesAnUncertainCommitFailure) {
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size>
          page{};
  TransactionFakeVm fake;
  fake.failed_commit_call = 1U;
  const nalloc_vm_backend backend = transaction_backend(fake);
  nalloc_metadata_commit_record *const record = reset_record(34U);
  Initializer initializer;
  const nalloc_metadata_transaction_result result =
      nalloc_metadata_transaction_execute(
          record, nalloc_owner_token_make(5U), &backend,
          reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
          initialize_page, &initializer);
  EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(initializer.calls, 0U);
  EXPECT_EQ(fake.decommit_calls.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_QUARANTINED);
}

TEST(MetadataTransaction, RetriesOnlyAfterSuccessfulInitializationRollback) {
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size>
          page{};
  TransactionFakeVm fake;
  const nalloc_vm_backend backend = transaction_backend(fake);
  nalloc_metadata_commit_record *const record = reset_record(35U);
  Initializer initializer;
  initializer.failed_call = 1U;

  const nalloc_metadata_transaction_result failed =
      nalloc_metadata_transaction_execute(
          record, nalloc_owner_token_make(6U), &backend,
          reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
          initialize_page, &initializer);
  EXPECT_EQ(failed.outcome, NALLOC_METADATA_TRANSACTION_RETRYABLE);
  EXPECT_EQ(failed.operation_status, NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(fake.decommit_calls.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_UNCOMMITTED);

  const nalloc_metadata_transaction_result retry =
      nalloc_metadata_transaction_execute(
          record, nalloc_owner_token_make(7U), &backend,
          reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
          initialize_page, &initializer);
  EXPECT_EQ(retry.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 2U);
  EXPECT_EQ(snapshot_of(record).generation, 2U);
}

TEST(MetadataTransaction, QuarantinesWhenInitializationRollbackIsUncertain) {
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size>
          page{};
  TransactionFakeVm fake;
  fake.failed_decommit_call = 1U;
  const nalloc_vm_backend backend = transaction_backend(fake);
  nalloc_metadata_commit_record *const record = reset_record(36U);
  Initializer initializer;
  initializer.failed_call = 1U;
  const nalloc_metadata_transaction_result result =
      nalloc_metadata_transaction_execute(
          record, nalloc_owner_token_make(8U), &backend,
          reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
          initialize_page, &initializer);
  EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(snapshot_of(record).state, NALLOC_METADATA_QUARANTINED);
}

TEST(MetadataTransaction, RejectsInvalidWorkBeforeClaimingOrCallingVm) {
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size>
          page{};
  TransactionFakeVm fake;
  const nalloc_vm_backend backend = transaction_backend(fake);
  nalloc_metadata_commit_record *const record = reset_record(37U);
  Initializer initializer;
  EXPECT_EQ(nalloc_metadata_transaction_execute(
                record, nalloc_owner_token_make(9U), &backend,
                reinterpret_cast<std::uintptr_t>(page.data()) + 1U, page.size(),
                initialize_page, &initializer)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(nalloc_metadata_transaction_execute(
                record, nalloc_owner_token_make(9U), &backend,
                reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
                nullptr, &initializer)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(nalloc_metadata_transaction_execute(
                record, nalloc_owner_token_invalid(), &backend,
                reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
                initialize_page, &initializer)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  nalloc_vm_backend incomplete = backend;
  incomplete.commit = nullptr;
  EXPECT_EQ(nalloc_metadata_transaction_execute(
                record, nalloc_owner_token_make(9U), &incomplete,
                reinterpret_cast<std::uintptr_t>(page.data()), page.size(),
                initialize_page, &initializer)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(nalloc_metadata_transaction_execute(
                record, nalloc_owner_token_make(9U), &backend,
                reinterpret_cast<std::uintptr_t>(page.data()), 3U,
                initialize_page, &initializer)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(snapshot_of(record).raw, 0U);
}

struct PlaneStorage {
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size> root{};
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size> state{};
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size> lifecycle{};
  alignas(TransactionFakeVm::page_size)
      std::array<std::byte, TransactionFakeVm::page_size> chunk{};
};

nalloc_geometry_layout plane_layout(PlaneStorage &storage) {
  nalloc_geometry_layout layout{};
  layout.page_size = TransactionFakeVm::page_size;
  layout.geometry.chunk_count = NALLOC_CHUNK_PAGES;
  layout.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE] =
      reinterpret_cast<std::uintptr_t>(storage.lifecycle.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] =
      storage.lifecycle.size();
  layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] =
      reinterpret_cast<std::uintptr_t>(storage.chunk.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = storage.chunk.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      storage.state.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
      reinterpret_cast<std::uintptr_t>(storage.root.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = storage.root.size();
  return layout;
}

void initialize_plane_root(PlaneStorage &storage) {
  ASSERT_TRUE(nalloc_metadata_commit_array_initialize(
      reinterpret_cast<nalloc_metadata_commit_record *>(storage.root.data()),
      storage.root.size() / NALLOC_METADATA_COMMIT_RECORD_BYTES));
}

TEST(MetadataPlane, LazilyCommitsStateOnceBeforeIndependentTargetPages) {
  PlaneStorage storage;
  initialize_plane_root(storage);
  const nalloc_geometry_layout layout = plane_layout(storage);
  TransactionFakeVm fake;
  const nalloc_vm_backend backend = transaction_backend(fake);
  Initializer initializer;

  const nalloc_metadata_transaction_result lifecycle =
      nalloc_metadata_page_ensure(
          &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
          reinterpret_cast<std::uintptr_t>(storage.lifecycle.data()),
          nalloc_owner_token_make(10U), &backend, initialize_page,
          &initializer);
  EXPECT_EQ(lifecycle.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 2U);

  const nalloc_metadata_transaction_result chunk = nalloc_metadata_page_ensure(
      &layout, NALLOC_GEOMETRY_REGION_CHUNK,
      reinterpret_cast<std::uintptr_t>(storage.chunk.data()),
      nalloc_owner_token_make(11U), &backend, initialize_page, &initializer);
  EXPECT_EQ(chunk.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 3U);
  EXPECT_EQ(initializer.calls, 2U);

  const nalloc_metadata_transaction_result again = nalloc_metadata_page_ensure(
      &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
      reinterpret_cast<std::uintptr_t>(storage.lifecycle.data()),
      nalloc_owner_token_make(12U), &backend, initialize_page, &initializer);
  EXPECT_EQ(again.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 3U);
  EXPECT_EQ(initializer.calls, 2U);
}

TEST(MetadataPlane, QuarantinesFailedStateCommitWithoutTouchingTarget) {
  PlaneStorage storage;
  initialize_plane_root(storage);
  const nalloc_geometry_layout layout = plane_layout(storage);
  TransactionFakeVm fake;
  fake.failed_commit_call = 1U;
  const nalloc_vm_backend backend = transaction_backend(fake);
  Initializer initializer;
  const nalloc_metadata_transaction_result result = nalloc_metadata_page_ensure(
      &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
      reinterpret_cast<std::uintptr_t>(storage.lifecycle.data()),
      nalloc_owner_token_make(16U), &backend, initialize_page, &initializer);
  EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(initializer.calls, 0U);
  EXPECT_EQ(snapshot_of(reinterpret_cast<nalloc_metadata_commit_record *>(
                            storage.root.data()))
                .state,
            NALLOC_METADATA_QUARANTINED);
}

TEST(MetadataPlane, QuarantinesFailedTargetAfterPublishingStatePage) {
  PlaneStorage storage;
  initialize_plane_root(storage);
  const nalloc_geometry_layout layout = plane_layout(storage);
  TransactionFakeVm fake;
  fake.failed_commit_call = 2U;
  const nalloc_vm_backend backend = transaction_backend(fake);
  Initializer initializer;
  const nalloc_metadata_transaction_result result = nalloc_metadata_page_ensure(
      &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
      reinterpret_cast<std::uintptr_t>(storage.lifecycle.data()),
      nalloc_owner_token_make(17U), &backend, initialize_page, &initializer);
  EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 2U);
  EXPECT_EQ(initializer.calls, 0U);
  EXPECT_EQ(snapshot_of(reinterpret_cast<nalloc_metadata_commit_record *>(
                            storage.root.data()))
                .state,
            NALLOC_METADATA_COMMITTED);
  EXPECT_EQ(snapshot_of(reinterpret_cast<nalloc_metadata_commit_record *>(
                            storage.state.data()))
                .state,
            NALLOC_METADATA_QUARANTINED);
}

TEST(MetadataPlane, SkipsTargetWhenAnotherThreadOwnsItsStatePage) {
  PlaneStorage storage;
  initialize_plane_root(storage);
  const nalloc_geometry_layout layout = plane_layout(storage);
  TransactionFakeVm fake;
  fake.blocked_address = reinterpret_cast<std::uintptr_t>(storage.state.data());
  const nalloc_vm_backend backend = transaction_backend(fake);
  Initializer initializer;
  nalloc_metadata_transaction_result owner_result{};

  std::thread owner([&] {
    owner_result = nalloc_metadata_page_ensure(
        &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
        reinterpret_cast<std::uintptr_t>(storage.lifecycle.data()),
        nalloc_owner_token_make(13U), &backend, initialize_page, &initializer);
  });
  while (!fake.blocked_entered.load(std::memory_order_acquire)) {
  }
  const nalloc_metadata_transaction_result skipped =
      nalloc_metadata_page_ensure(
          &layout, NALLOC_GEOMETRY_REGION_CHUNK,
          reinterpret_cast<std::uintptr_t>(storage.chunk.data()),
          nalloc_owner_token_make(14U), &backend, initialize_page,
          &initializer);
  EXPECT_EQ(skipped.outcome, NALLOC_METADATA_TRANSACTION_SKIPPED);
  EXPECT_EQ(fake.commit_calls.load(std::memory_order_relaxed), 1U);
  fake.blocked_release.store(true, std::memory_order_release);
  owner.join();
  EXPECT_EQ(owner_result.outcome, NALLOC_METADATA_TRANSACTION_READY);

  const nalloc_metadata_transaction_result retry = nalloc_metadata_page_ensure(
      &layout, NALLOC_GEOMETRY_REGION_CHUNK,
      reinterpret_cast<std::uintptr_t>(storage.chunk.data()),
      nalloc_owner_token_make(14U), &backend, initialize_page, &initializer);
  EXPECT_EQ(retry.outcome, NALLOC_METADATA_TRANSACTION_READY);
}

TEST(MetadataPlanePlatform, CommitsStateThenLifecycleWithRealVm) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  const nalloc_vm_status bootstrap =
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout);
  if (bootstrap != NALLOC_VM_OK) {
    if (nalloc_geometry_layout_has_reservations(&layout)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
    }
    GTEST_SKIP() << "platform address space cannot host G1";
  }
  std::uintptr_t lifecycle = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_lifecycle_record_checked(
      &layout, nalloc_chunk_id_make(0U), &lifecycle));
  const nalloc_metadata_transaction_result result =
      nalloc_metadata_page_ensure(&layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
                                  lifecycle, nalloc_owner_token_make(15U),
                                  backend, initialize_lifecycle_page, nullptr);
  EXPECT_EQ(result.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OK);
  nalloc_chunk_lifecycle_snapshot snapshot{};
  EXPECT_TRUE(nalloc_chunk_lifecycle_snapshot_read(
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      reinterpret_cast<nalloc_chunk_lifecycle_record *>(lifecycle), &snapshot));
  EXPECT_EQ(snapshot.raw, 0U);
  EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
}

} // namespace
