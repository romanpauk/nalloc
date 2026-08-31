#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/node_pool.h"
#include "nalloc/internal/registry_plane.h"

namespace {

constexpr std::size_t page_size = 4096U;
constexpr std::size_t node_storage_bytes = 8U * page_size;

struct NodePoolStorage {
  alignas(page_size) std::array<std::byte, node_storage_bytes> first_node{};
  alignas(page_size) std::array<std::byte, node_storage_bytes> second_node{};
  alignas(page_size) std::array<std::byte, page_size> root{};
  alignas(page_size) std::array<std::byte, page_size> commit_state{};
  alignas(page_size) std::array<std::byte, 4U * page_size> registry{};
};

struct NodePoolVm {
  NodePoolStorage *storage{};
  std::atomic<unsigned int> reserve_calls{0U};
  std::atomic<unsigned int> commit_calls{0U};
  std::atomic<unsigned int> release_calls{0U};
  unsigned int failed_reserve_call{};
  unsigned int failed_commit_call{};
  unsigned int failed_release_call{};
  std::uintptr_t blocked_address{};
  std::atomic<bool> blocked_entered{false};
  std::atomic<bool> blocked_release{false};
  std::uintptr_t first_commit_address{};
  std::size_t first_commit_bytes{};
};

nalloc_vm_status node_pool_query(void *, nalloc_vm_info *info) {
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status node_pool_reserve(void *context, std::size_t bytes,
                                   std::size_t alignment,
                                   nalloc_vm_region *region) {
  auto &vm = *static_cast<NodePoolVm *>(context);
  const unsigned int call =
      vm.reserve_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  if (call == vm.failed_reserve_call) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  if (bytes > node_storage_bytes || alignment != page_size || call > 2U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const auto base = reinterpret_cast<std::uintptr_t>(
      call == 1U ? vm.storage->first_node.data()
                 : vm.storage->second_node.data());
  *region = {base, bytes};
  return NALLOC_VM_OK;
}

nalloc_vm_status node_pool_commit(void *context, std::uintptr_t address,
                                  std::size_t bytes) {
  auto &vm = *static_cast<NodePoolVm *>(context);
  const unsigned int call =
      vm.commit_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  if (call == 1U) {
    vm.first_commit_address = address;
    vm.first_commit_bytes = bytes;
  }
  if (address == vm.blocked_address) {
    vm.blocked_entered.store(true, std::memory_order_release);
    while (!vm.blocked_release.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
  }
  if (call == vm.failed_commit_call) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status node_pool_decommit(void *, std::uintptr_t address,
                                    std::size_t bytes) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status node_pool_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_OK;
}

nalloc_vm_status node_pool_protect(void *, std::uintptr_t, std::size_t,
                                   nalloc_vm_access) {
  return NALLOC_VM_OK;
}

nalloc_vm_status node_pool_release(void *context, nalloc_vm_region) {
  auto &vm = *static_cast<NodePoolVm *>(context);
  const unsigned int call =
      vm.release_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  return call == vm.failed_release_call ? NALLOC_VM_SYSTEM_ERROR : NALLOC_VM_OK;
}

nalloc_vm_backend node_pool_backend(NodePoolVm &vm) {
  return {&vm,
          node_pool_query,
          node_pool_reserve,
          node_pool_commit,
          node_pool_decommit,
          node_pool_range,
          node_pool_protect,
          node_pool_release,
          nalloc_vm_unsupported_huge_page};
}

nalloc_geometry_layout node_pool_layout(NodePoolStorage &storage) {
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.geometry.chunk_count = 8U * NALLOC_CHUNK_CLAIM_CAPACITY;
  layout.ordinary_chunk_count = layout.geometry.chunk_count;
  layout.geometry.page_count = layout.geometry.chunk_count * NALLOC_CHUNK_PAGES;
  layout.bases[NALLOC_GEOMETRY_REGION_REGISTRY] =
      reinterpret_cast<std::uintptr_t>(storage.registry.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY] =
      storage.registry.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      storage.commit_state.size();
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
      reinterpret_cast<std::uintptr_t>(storage.root.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = storage.root.size();
  return layout;
}

void initialize_root(NodePoolStorage &storage) {
  ASSERT_TRUE(nalloc_metadata_commit_array_initialize(
      reinterpret_cast<nalloc_metadata_commit_record *>(storage.root.data()),
      storage.root.size() / NALLOC_METADATA_COMMIT_RECORD_BYTES));
}

constexpr nalloc_node_pool_config config(std::uint32_t first_group = 2U,
                                         std::uint32_t group_count = 3U,
                                         std::uint16_t first_slot = 60U,
                                         std::uint16_t slot_count = 70U) {
  return {first_group, group_count, first_slot, slot_count};
}

TEST(NodePool, BootstrapsGuardedPlanesBeforePublishingComponents) {
  NodePoolStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = node_pool_layout(storage);
  NodePoolVm vm{&storage};
  const nalloc_vm_backend backend = node_pool_backend(vm);
  nalloc_node_pool pool{};

  const nalloc_node_pool_result result =
      nalloc_node_pool_bootstrap(&backend, &layout, config(), &pool);
  ASSERT_EQ(result.outcome, NALLOC_NODE_POOL_BOOTSTRAP_READY);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OK);
  EXPECT_TRUE(nalloc_node_pool_is_ready(&pool));
  EXPECT_EQ(sizeof(pool), NALLOC_NODE_POOL_HANDLE_BYTES);
  EXPECT_EQ(alignof(nalloc_node_pool), NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 5U);
  EXPECT_EQ(vm.first_commit_address,
            pool.reservation.base + pool.leading_guard_bytes);
  EXPECT_EQ(vm.first_commit_bytes, pool.usable_bytes);

  nalloc_node_pool_components components{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool, &layout, &components));
  const std::uintptr_t usable =
      pool.reservation.base + pool.leading_guard_bytes;
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.claim_directory),
            usable + NALLOC_NODE_POOL_DIRECTORY_OFFSET);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.abandoned),
            usable + NALLOC_NODE_POOL_ABANDONED_OFFSET);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.slot_pool),
            usable + NALLOC_NODE_POOL_SLOT_POOL_OFFSET);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.maintenance),
            usable + NALLOC_NODE_POOL_MAINTENANCE_OFFSET);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.claim_groups),
            usable + NALLOC_NODE_POOL_GROUPS_OFFSET);
  EXPECT_EQ(components.first_slot, 60U);
  EXPECT_EQ(components.slot_count, 70U);
  EXPECT_EQ(components.group_count, 3U);

  nalloc_slot_id slot = nalloc_slot_id_invalid();
  ASSERT_EQ(
      nalloc_registry_slot_pool_try_acquire(components.slot_pool, 65U, &slot),
      NALLOC_REGISTRY_SLOT_POOL_ACQUIRED);
  EXPECT_EQ(slot.value, 125U);

  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  std::uint32_t claimed_group = UINT32_MAX;
  ASSERT_EQ(nalloc_chunk_claim_directory_try_claim(
                components.claim_directory, components.claim_groups,
                components.group_count, 0U, 0U, 1U, &chunk, &claimed_group),
            NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED);
  EXPECT_EQ(chunk.value, 2U * NALLOC_CHUNK_CLAIM_CAPACITY);
  EXPECT_EQ(claimed_group, 0U);
  EXPECT_TRUE(nalloc_chunk_claim_directory_try_release(
      components.claim_directory, components.claim_groups,
      components.group_count, chunk));
  EXPECT_TRUE(
      nalloc_registry_slot_pool_try_release(components.slot_pool, slot));
  EXPECT_TRUE(nalloc_node_pool_is_canonical(&pool, &layout));

  EXPECT_EQ(nalloc_node_pool_release(&backend, &pool), NALLOC_VM_OK);
  EXPECT_FALSE(nalloc_node_pool_has_reservation(&pool));
  EXPECT_FALSE(nalloc_node_pool_is_ready(&pool));
}

TEST(NodePool, PublishesRangeForMetadataOnlyAbandonedDiscovery) {
  NodePoolStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = node_pool_layout(storage);
  NodePoolVm vm{&storage};
  const nalloc_vm_backend backend = node_pool_backend(vm);
  nalloc_node_pool pool{};
  ASSERT_EQ(
      nalloc_node_pool_bootstrap(&backend, &layout, config(), &pool).outcome,
      NALLOC_NODE_POOL_BOOTSTRAP_READY);
  nalloc_node_pool_components components{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool, &layout, &components));

  nalloc_slot_id slot = nalloc_slot_id_invalid();
  ASSERT_EQ(
      nalloc_registry_slot_pool_try_acquire(components.slot_pool, 2U, &slot),
      NALLOC_REGISTRY_SLOT_POOL_ACQUIRED);
  nalloc_owner_token token = nalloc_owner_token_invalid();
  nalloc_owner_registry_record *record = nullptr;
  ASSERT_TRUE(nalloc_registry_plane_resolve(&layout, slot.value, &record));
  ASSERT_EQ(nalloc_owner_registry_activate(record, slot.value, &token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_abandon(record, token),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_abandoned_set_publish_range(
                components.abandoned, components.registry_records,
                components.first_slot, components.slot_count, token),
            NALLOC_ABANDONED_SET_OK);
  nalloc_owner_token adopting = nalloc_owner_token_invalid();
  ASSERT_EQ(nalloc_abandoned_set_try_adopt_range(
                components.abandoned, components.registry_records,
                components.first_slot, components.slot_count, 0U, 2U,
                &adopting),
            NALLOC_ABANDONED_SET_OK);
  EXPECT_TRUE(nalloc_owner_token_equal(adopting, token));
  EXPECT_TRUE(nalloc_node_pool_is_canonical(&pool, &layout));
  EXPECT_EQ(nalloc_node_pool_release(&backend, &pool), NALLOC_VM_OK);
}

TEST(NodePool, RollsBackReserveCommitAndEveryRegistryPreparationFailure) {
  {
    NodePoolStorage storage;
    initialize_root(storage);
    nalloc_geometry_layout layout = node_pool_layout(storage);
    NodePoolVm vm{&storage};
    vm.failed_reserve_call = 1U;
    const nalloc_vm_backend backend = node_pool_backend(vm);
    nalloc_node_pool pool{};
    const nalloc_node_pool_result result =
        nalloc_node_pool_bootstrap(&backend, &layout, config(), &pool);
    EXPECT_EQ(result.outcome, NALLOC_NODE_POOL_BOOTSTRAP_FAILED);
    EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
    EXPECT_FALSE(nalloc_node_pool_has_reservation(&pool));
    EXPECT_EQ(vm.release_calls.load(std::memory_order_relaxed), 0U);
  }

  for (unsigned int failed_commit = 1U; failed_commit <= 5U; ++failed_commit) {
    NodePoolStorage storage;
    initialize_root(storage);
    nalloc_geometry_layout layout = node_pool_layout(storage);
    NodePoolVm vm{&storage};
    vm.failed_commit_call = failed_commit;
    const nalloc_vm_backend backend = node_pool_backend(vm);
    nalloc_node_pool pool{};
    const nalloc_node_pool_result result =
        nalloc_node_pool_bootstrap(&backend, &layout, config(), &pool);
    EXPECT_EQ(result.outcome, failed_commit == 1U
                                  ? NALLOC_NODE_POOL_BOOTSTRAP_FAILED
                                  : NALLOC_NODE_POOL_BOOTSTRAP_QUARANTINED)
        << failed_commit;
    EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY)
        << failed_commit;
    EXPECT_FALSE(nalloc_node_pool_has_reservation(&pool)) << failed_commit;
    EXPECT_EQ(vm.release_calls.load(std::memory_order_relaxed), 1U)
        << failed_commit;
  }
}

TEST(NodePool, PreservesCleanupOnlyHandleWhenRollbackReleaseFails) {
  NodePoolStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = node_pool_layout(storage);
  NodePoolVm vm{&storage};
  vm.failed_commit_call = 1U;
  vm.failed_release_call = 1U;
  const nalloc_vm_backend backend = node_pool_backend(vm);
  nalloc_node_pool pool{};

  const nalloc_node_pool_result result =
      nalloc_node_pool_bootstrap(&backend, &layout, config(), &pool);
  EXPECT_EQ(result.outcome, NALLOC_NODE_POOL_BOOTSTRAP_CLEANUP_REQUIRED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_SYSTEM_ERROR);
  EXPECT_TRUE(nalloc_node_pool_has_reservation(&pool));
  EXPECT_FALSE(nalloc_node_pool_is_ready(&pool));
  EXPECT_EQ(pool.state, NALLOC_NODE_POOL_CLEANUP);

  vm.failed_release_call = 0U;
  EXPECT_EQ(nalloc_node_pool_release(&backend, &pool), NALLOC_VM_OK);
  EXPECT_FALSE(nalloc_node_pool_has_reservation(&pool));
}

TEST(NodePool, MakesAReadyNodeCleanupOnlyBeforeFailedFinalRelease) {
  NodePoolStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = node_pool_layout(storage);
  NodePoolVm vm{&storage};
  vm.failed_release_call = 1U;
  const nalloc_vm_backend backend = node_pool_backend(vm);
  nalloc_node_pool pool{};
  ASSERT_EQ(
      nalloc_node_pool_bootstrap(&backend, &layout, config(), &pool).outcome,
      NALLOC_NODE_POOL_BOOTSTRAP_READY);
  const nalloc_vm_region reservation = pool.reservation;

  EXPECT_EQ(nalloc_node_pool_release(&backend, &pool), NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(pool.reservation.base, reservation.base);
  EXPECT_EQ(pool.reservation.bytes, reservation.bytes);
  EXPECT_EQ(pool.state, NALLOC_NODE_POOL_CLEANUP);
  EXPECT_FALSE(nalloc_node_pool_is_ready(&pool));
  nalloc_node_pool_components components{};
  EXPECT_FALSE(nalloc_node_pool_resolve(&pool, &layout, &components));

  vm.failed_release_call = 0U;
  EXPECT_EQ(nalloc_node_pool_release(&backend, &pool), NALLOC_VM_OK);
  EXPECT_FALSE(nalloc_node_pool_has_reservation(&pool));
}

TEST(NodePool, SkipsAPageWhoseIndependentBootstrapOwnerIsPaused) {
  NodePoolStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = node_pool_layout(storage);
  NodePoolVm vm{&storage};
  vm.blocked_address =
      reinterpret_cast<std::uintptr_t>(storage.registry.data());
  const nalloc_vm_backend backend = node_pool_backend(vm);
  nalloc_node_pool first{};
  nalloc_node_pool second{};
  nalloc_node_pool_result first_result{};

  std::thread stalled([&] {
    first_result = nalloc_node_pool_bootstrap(&backend, &layout,
                                              config(0U, 1U, 0U, 1U), &first);
  });
  while (!vm.blocked_entered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  const nalloc_node_pool_result second_result = nalloc_node_pool_bootstrap(
      &backend, &layout, config(1U, 1U, 1U, 1U), &second);
  EXPECT_EQ(second_result.outcome, NALLOC_NODE_POOL_BOOTSTRAP_RETRYABLE);
  EXPECT_EQ(second_result.operation_status, NALLOC_VM_OK);
  EXPECT_FALSE(nalloc_node_pool_has_reservation(&second));

  vm.blocked_release.store(true, std::memory_order_release);
  stalled.join();
  ASSERT_EQ(first_result.outcome, NALLOC_NODE_POOL_BOOTSTRAP_READY);
  EXPECT_TRUE(nalloc_node_pool_is_ready(&first));
  EXPECT_EQ(nalloc_node_pool_release(&backend, &first), NALLOC_VM_OK);
}

TEST(NodePool, ChecksCeilingSizesDimensionsCorruptionAndOutputs) {
  std::size_t usable = 0U;
  std::size_t reservation = 0U;
  ASSERT_TRUE(nalloc_node_pool_try_sizes(page_size, page_size,
                                         NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY,
                                         &usable, &reservation));
  EXPECT_EQ(usable, 2105344U);
  EXPECT_EQ(reservation, 2113536U);
  ASSERT_TRUE(nalloc_node_pool_try_sizes(65536U, 65536U,
                                         NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY,
                                         &usable, &reservation));
  EXPECT_EQ(usable, 2162688U);
  EXPECT_EQ(reservation, 2293760U);
  EXPECT_FALSE(
      nalloc_node_pool_try_sizes(0U, page_size, 1U, &usable, &reservation));
  EXPECT_FALSE(nalloc_node_pool_try_sizes(page_size, page_size, 0U, &usable,
                                          &reservation));
  EXPECT_FALSE(nalloc_node_pool_try_sizes(
      page_size, page_size, NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY + 1U, &usable,
      &reservation));

  NodePoolStorage storage;
  initialize_root(storage);
  nalloc_geometry_layout layout = node_pool_layout(storage);
  NodePoolVm vm{&storage};
  const nalloc_vm_backend backend = node_pool_backend(vm);
  nalloc_node_pool pool{};
  layout.ordinary_chunk_count = 7U * NALLOC_CHUNK_CLAIM_CAPACITY;
  EXPECT_EQ(nalloc_node_pool_bootstrap(&backend, &layout,
                                       config(7U, 1U, 0U, 1U), &pool)
                .outcome,
            NALLOC_NODE_POOL_BOOTSTRAP_INVALID);
  EXPECT_EQ(nalloc_node_pool_bootstrap(&backend, &layout,
                                       config(8U, 1U, 0U, 1U), &pool)
                .outcome,
            NALLOC_NODE_POOL_BOOTSTRAP_INVALID);
  EXPECT_EQ(nalloc_node_pool_bootstrap(&backend, &layout,
                                       config(0U, 1U, 4095U, 1U), &pool)
                .outcome,
            NALLOC_NODE_POOL_BOOTSTRAP_INVALID);
  EXPECT_EQ(vm.reserve_calls.load(std::memory_order_relaxed), 0U);
  layout.ordinary_chunk_count = layout.geometry.chunk_count;

  nalloc_node_pool_components unchanged{
      reinterpret_cast<nalloc_chunk_claim_directory *>(1U),
      reinterpret_cast<nalloc_abandoned_set *>(1U),
      reinterpret_cast<nalloc_registry_slot_pool *>(1U),
      reinterpret_cast<nalloc_node_maintenance *>(1U),
      reinterpret_cast<nalloc_chunk_claim_group *>(1U),
      reinterpret_cast<nalloc_owner_registry_record *>(1U),
      1U,
      1U,
      1U};
  EXPECT_FALSE(nalloc_node_pool_resolve(&pool, &layout, &unchanged));
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(unchanged.claim_directory), 1U);
  EXPECT_EQ(nalloc_node_pool_release(&backend, &pool),
            NALLOC_VM_INVALID_ARGUMENT);

  ASSERT_EQ(
      nalloc_node_pool_bootstrap(&backend, &layout, config(), &pool).outcome,
      NALLOC_NODE_POOL_BOOTSTRAP_READY);
  pool.padding[0] = 1U;
  EXPECT_FALSE(nalloc_node_pool_is_canonical(&pool, &layout));
  pool.padding[0] = 0U;
  EXPECT_EQ(nalloc_node_pool_release(&backend, &pool), NALLOC_VM_OK);
}

TEST(NodePool, PlatformBackendGuardsAndPublishesOneNode) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  const nalloc_vm_status geometry_status =
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout);
  if (geometry_status != NALLOC_VM_OK) {
    if (nalloc_geometry_layout_has_reservations(&layout)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
    }
    GTEST_SKIP() << "platform address space cannot host G1";
  }

  nalloc_node_pool pool{};
  const nalloc_node_pool_result result = nalloc_node_pool_bootstrap(
      backend, &layout, config(0U, 1U, 0U, 65U), &pool);
  ASSERT_EQ(result.outcome, NALLOC_NODE_POOL_BOOTSTRAP_READY);
  EXPECT_TRUE(nalloc_node_pool_is_canonical(&pool, &layout));
  EXPECT_EQ(nalloc_node_pool_release(backend, &pool), NALLOC_VM_OK);
  EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
}

} // namespace
