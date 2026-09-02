#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/extent_pool.h"

namespace {

constexpr std::size_t page_size = 4096U;
constexpr std::size_t storage_bytes = std::size_t{128U} * 1024U;

struct ExtentPoolStorage {
  alignas(page_size) std::array<std::byte, storage_bytes> bytes{};
};

struct ExtentPoolVm {
  ExtentPoolStorage *storage{};
  std::atomic<unsigned int> reserve_calls{0U};
  std::atomic<unsigned int> commit_calls{0U};
  std::atomic<unsigned int> release_calls{0U};
  unsigned int failed_reserve_call{};
  unsigned int failed_commit_call{};
  unsigned int failed_release_call{};
  bool failed_query{};
  std::uintptr_t committed_address{};
  std::size_t committed_bytes{};
};

nalloc_vm_status extent_pool_query(void *context, nalloc_vm_info *info) {
  const auto &vm = *static_cast<ExtentPoolVm *>(context);
  if (vm.failed_query) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status extent_pool_reserve(void *context, std::size_t bytes,
                                     std::size_t alignment,
                                     nalloc_vm_region *region) {
  auto &vm = *static_cast<ExtentPoolVm *>(context);
  const unsigned int call =
      vm.reserve_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  if (call == vm.failed_reserve_call) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  const std::uintptr_t base =
      reinterpret_cast<std::uintptr_t>(vm.storage->bytes.data());
  if (call != 1U || alignment != page_size || bytes > storage_bytes ||
      base % alignment != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  *region = {base, bytes};
  return NALLOC_VM_OK;
}

nalloc_vm_status extent_pool_commit(void *context, std::uintptr_t address,
                                    std::size_t bytes) {
  auto &vm = *static_cast<ExtentPoolVm *>(context);
  const unsigned int call =
      vm.commit_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  vm.committed_address = address;
  vm.committed_bytes = bytes;
  if (call == vm.failed_commit_call) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status extent_pool_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_OK;
}

nalloc_vm_status extent_pool_protect(void *, std::uintptr_t, std::size_t,
                                     nalloc_vm_access) {
  return NALLOC_VM_OK;
}

nalloc_vm_status extent_pool_release(void *context, nalloc_vm_region) {
  auto &vm = *static_cast<ExtentPoolVm *>(context);
  const unsigned int call =
      vm.release_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  return call == vm.failed_release_call ? NALLOC_VM_SYSTEM_ERROR : NALLOC_VM_OK;
}

nalloc_vm_backend extent_pool_backend(ExtentPoolVm &vm) {
  return {&vm,
          extent_pool_query,
          extent_pool_reserve,
          extent_pool_commit,
          extent_pool_range,
          extent_pool_range,
          extent_pool_protect,
          extent_pool_release,
          nalloc_vm_unsupported_huge_page};
}

nalloc_geometry_layout extent_pool_layout(nalloc_geometry_profile profile) {
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.geometry.profile = profile;
  layout.geometry.chunk_count =
      nalloc_extent_partition_records[profile].chunk_count;
  layout.ordinary_chunk_count =
      nalloc_extent_partition_records[profile].ordinary_chunk_count;
  return layout;
}

TEST(ExtentPool, FreezesProfileCeilingsAndGuardedSizes) {
  constexpr std::array<std::uint16_t, 3U> expected_groups{1510U, 386U, 112U};
  constexpr std::array<std::size_t, 3U> expected_usable{102400U, 32768U,
                                                        12288U};
  constexpr std::array<std::size_t, 3U> expected_reservation{110592U, 40960U,
                                                             20480U};
  for (nalloc_geometry_profile profile = 0U;
       profile < NALLOC_EXTENT_PARTITION_PROFILE_COUNT; ++profile) {
    std::uint16_t groups = 0U;
    std::size_t usable = 0U;
    std::size_t reservation = 0U;
    ASSERT_TRUE(nalloc_extent_pool_try_sizes(page_size, page_size, profile,
                                             &groups, &usable, &reservation));
    EXPECT_EQ(groups, expected_groups[profile]);
    EXPECT_EQ(usable, expected_usable[profile]);
    EXPECT_EQ(reservation, expected_reservation[profile]);
  }
  std::uint16_t groups = 0U;
  std::size_t usable = 0U;
  std::size_t reservation = 0U;
  EXPECT_FALSE(nalloc_extent_pool_try_sizes(0U, page_size, 0U, &groups, &usable,
                                            &reservation));
  EXPECT_FALSE(nalloc_extent_pool_try_sizes(
      page_size, page_size, NALLOC_EXTENT_PARTITION_PROFILE_COUNT, &groups,
      &usable, &reservation));
  EXPECT_EQ(sizeof(nalloc_extent_pool_directory),
            NALLOC_EXTENT_POOL_DIRECTORY_BYTES);
  EXPECT_EQ(sizeof(nalloc_extent_pool), NALLOC_EXTENT_POOL_HANDLE_BYTES);
  EXPECT_EQ(alignof(nalloc_extent_pool), NALLOC_CACHE_LINE_BYTES);
}

TEST(ExtentPool, BootstrapsEveryGeneratedGroupBeforePublishing) {
  ExtentPoolStorage storage;
  ExtentPoolVm vm{&storage};
  const nalloc_vm_backend backend = extent_pool_backend(vm);
  const nalloc_geometry_layout layout = extent_pool_layout(NALLOC_GEOMETRY_G16);
  nalloc_extent_pool pool{};

  const nalloc_extent_pool_status status =
      nalloc_extent_pool_bootstrap(&backend, &layout, &pool);
  ASSERT_EQ(status.outcome, NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED);
  EXPECT_EQ(status.operation_status, NALLOC_VM_OK);
  EXPECT_TRUE(nalloc_extent_pool_is_published(&pool));
  EXPECT_TRUE(nalloc_extent_pool_atomics_are_lock_free(&pool));
  EXPECT_TRUE(nalloc_extent_pool_is_canonical(&pool));
  EXPECT_EQ(pool.group_count, NALLOC_EXTENT_POOL_GROUP_COUNT_MAX);
  EXPECT_EQ(vm.committed_address,
            pool.reservation.base + pool.leading_guard_bytes);
  EXPECT_EQ(vm.committed_bytes, pool.usable_bytes);

  nalloc_extent_pool_components components{};
  ASSERT_TRUE(nalloc_extent_pool_resolve(&pool, &components));
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.directory),
            vm.committed_address + NALLOC_EXTENT_POOL_DIRECTORY_OFFSET);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.groups),
            vm.committed_address + NALLOC_EXTENT_POOL_GROUPS_OFFSET);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.groups) %
                NALLOC_CACHE_LINE_BYTES,
            0U);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.groups) % page_size,
            0U);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(components.groups) -
                reinterpret_cast<std::uintptr_t>(components.directory),
            NALLOC_EXTENT_POOL_DIRECTORY_PAGE_BYTES);
  std::uint16_t flattened = 0U;
  for (std::uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
    const auto &extent_class = components.directory->extent_classes[index];
    EXPECT_EQ(extent_class.first_group, flattened);
    std::uint16_t expected = 0U;
    ASSERT_TRUE(nalloc_extent_partition_try_group_count(
        NALLOC_GEOMETRY_G16, nalloc_extent_class_id_make(index), &expected));
    EXPECT_EQ(extent_class.group_count, expected);
    flattened = static_cast<std::uint16_t>(flattened + expected);
  }
  EXPECT_EQ(flattened, components.group_count);
  EXPECT_EQ(nalloc_extent_pool_release(&backend, &pool), NALLOC_VM_OK);
  EXPECT_FALSE(nalloc_extent_pool_has_reservation(&pool));
}

TEST(ExtentPool, ClaimsAcrossGroupsAndReleasesExactAnchors) {
  ExtentPoolStorage storage;
  ExtentPoolVm vm{&storage};
  const nalloc_vm_backend backend = extent_pool_backend(vm);
  const nalloc_geometry_layout layout = extent_pool_layout(NALLOC_GEOMETRY_G1);
  nalloc_extent_pool pool{};
  ASSERT_EQ(nalloc_extent_pool_bootstrap(&backend, &layout, &pool).outcome,
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED);

  const auto extent_class = nalloc_extent_class_id_make(0U);
  std::array<nalloc_extent_group_id, 257U> groups{};
  std::array<nalloc_page_id, 257U> pages{};
  for (std::size_t index = 0U; index < pages.size(); ++index) {
    nalloc_extent_id extent = nalloc_extent_id_invalid();
    ASSERT_TRUE(nalloc_extent_pool_try_claim(
        &pool, extent_class, nalloc_extent_group_id_make(0U),
        nalloc_extent_id_make(0U), &groups[index], &extent, &pages[index]));
    EXPECT_EQ(groups[index].value, index < 256U ? 0U : 1U);
  }
  for (std::size_t index = 0U; index < pages.size(); ++index) {
    EXPECT_TRUE(nalloc_extent_pool_try_release_extent(
        &pool, extent_class, groups[index], pages[index]));
    EXPECT_FALSE(nalloc_extent_pool_try_release_extent(
        &pool, extent_class, groups[index], pages[index]));
  }
  EXPECT_EQ(nalloc_extent_pool_release(&backend, &pool), NALLOC_VM_OK);
}

TEST(ExtentPool, ClaimsOneExactGroupExtentWithoutScanning) {
  ExtentPoolStorage storage;
  ExtentPoolVm vm{&storage};
  const nalloc_vm_backend backend = extent_pool_backend(vm);
  const nalloc_geometry_layout layout = extent_pool_layout(NALLOC_GEOMETRY_G1);
  nalloc_extent_pool pool{};
  ASSERT_EQ(nalloc_extent_pool_bootstrap(&backend, &layout, &pool).outcome,
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED);

  const auto extent_class = nalloc_extent_class_id_make(0U);
  const auto group = nalloc_extent_group_id_make(1U);
  const auto extent = nalloc_extent_id_make(0U);
  nalloc_page_id anchor = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_extent_pool_try_claim_extent(&pool, extent_class, group,
                                                  extent, &anchor));
  const auto &span = nalloc_extent_partition_class_spans[NALLOC_GEOMETRY_G1]
                                                        [extent_class.value];
  const auto &record = nalloc_extent_class_records[extent_class.value];
  EXPECT_EQ(anchor.value,
            (span.first_chunk +
             NALLOC_EXTENT_CLASS_GROUP_CAPACITY * record.stride_chunks) *
                NALLOC_CHUNK_PAGES);
  EXPECT_FALSE(nalloc_extent_pool_try_claim_extent(&pool, extent_class, group,
                                                   extent, &anchor));
  EXPECT_TRUE(nalloc_extent_pool_try_release_extent(&pool, extent_class, group,
                                                    anchor));
  EXPECT_EQ(nalloc_extent_pool_release(&backend, &pool), NALLOC_VM_OK);
}

TEST(ExtentPool, ExhaustsACompleteExtentClassWithoutDuplicateClaims) {
  ExtentPoolStorage storage;
  ExtentPoolVm vm{&storage};
  const nalloc_vm_backend backend = extent_pool_backend(vm);
  const nalloc_geometry_layout layout = extent_pool_layout(NALLOC_GEOMETRY_G1);
  nalloc_extent_pool pool{};
  ASSERT_EQ(nalloc_extent_pool_bootstrap(&backend, &layout, &pool).outcome,
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED);

  const auto extent_class = nalloc_extent_class_id_make(0U);
  const std::size_t extent_count =
      nalloc_extent_partition_class_spans[NALLOC_GEOMETRY_G1][0U].extent_count;
  std::vector<nalloc_extent_group_id> groups(extent_count);
  std::vector<nalloc_page_id> pages(extent_count);
  for (std::size_t index = 0U; index < extent_count; ++index) {
    nalloc_extent_id extent = nalloc_extent_id_invalid();
    ASSERT_TRUE(nalloc_extent_pool_try_claim(
        &pool, extent_class, nalloc_extent_group_id_make(0U),
        nalloc_extent_id_make(0U), &groups[index], &extent, &pages[index]));
  }
  nalloc_extent_group_id unchanged_group = nalloc_extent_group_id_invalid();
  nalloc_extent_id unchanged_extent = nalloc_extent_id_invalid();
  nalloc_page_id unchanged_page = nalloc_page_id_invalid();
  EXPECT_FALSE(nalloc_extent_pool_try_claim(
      &pool, extent_class, nalloc_extent_group_id_make(0U),
      nalloc_extent_id_make(0U), &unchanged_group, &unchanged_extent,
      &unchanged_page));
  EXPECT_FALSE(nalloc_extent_group_id_is_valid(unchanged_group));
  EXPECT_FALSE(nalloc_extent_id_is_valid(unchanged_extent));
  EXPECT_FALSE(nalloc_page_id_is_valid(unchanged_page));
  for (std::size_t index = 0U; index < extent_count; ++index) {
    EXPECT_TRUE(nalloc_extent_pool_try_release_extent(
        &pool, extent_class, groups[index], pages[index]));
  }
  EXPECT_EQ(nalloc_extent_pool_release(&backend, &pool), NALLOC_VM_OK);
}

TEST(ExtentPool, ConcurrentClaimsRemainUniqueAcrossGroupBoundary) {
  ExtentPoolStorage storage;
  ExtentPoolVm vm{&storage};
  const nalloc_vm_backend backend = extent_pool_backend(vm);
  const nalloc_geometry_layout layout = extent_pool_layout(NALLOC_GEOMETRY_G1);
  nalloc_extent_pool pool{};
  ASSERT_EQ(nalloc_extent_pool_bootstrap(&backend, &layout, &pool).outcome,
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED);

  constexpr std::size_t thread_count = 8U;
  constexpr std::size_t per_thread = 64U;
  constexpr std::size_t claim_count = thread_count * per_thread;
  std::array<std::atomic<unsigned int>, claim_count> seen{};
  std::array<nalloc_extent_group_id, claim_count> groups{};
  std::array<nalloc_page_id, claim_count> pages{};
  std::atomic<bool> failed{false};
  const auto extent_class = nalloc_extent_class_id_make(0U);
  const auto &span =
      nalloc_extent_partition_class_spans[NALLOC_GEOMETRY_G1][0U];
  const std::uint32_t stride = nalloc_extent_class_records[0U].stride_chunks;
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      for (std::size_t local = 0U; local < per_thread; ++local) {
        const std::size_t output = thread * per_thread + local;
        nalloc_extent_id extent = nalloc_extent_id_invalid();
        if (!nalloc_extent_pool_try_claim(
                &pool, extent_class,
                nalloc_extent_group_id_make(
                    static_cast<std::uint16_t>(thread % 2U)),
                nalloc_extent_id_make(static_cast<std::uint16_t>(local)),
                &groups[output], &extent, &pages[output])) {
          failed.store(true, std::memory_order_relaxed);
          return;
        }
        const std::uint32_t chunk =
            pages[output].value >> NALLOC_CHUNK_PAGE_SHIFT;
        const std::uint32_t ordinal = (chunk - span.first_chunk) / stride;
        if (ordinal >= seen.size() ||
            seen[ordinal].fetch_add(1U, std::memory_order_relaxed) != 0U) {
          failed.store(true, std::memory_order_relaxed);
        }
      }
    });
  }
  for (auto &thread : threads) {
    thread.join();
  }
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  for (std::size_t index = 0U; index < pages.size(); ++index) {
    EXPECT_TRUE(nalloc_extent_pool_try_release_extent(
        &pool, extent_class, groups[index], pages[index]));
  }
  EXPECT_TRUE(nalloc_extent_pool_is_canonical(&pool));
  EXPECT_EQ(nalloc_extent_pool_release(&backend, &pool), NALLOC_VM_OK);
}

TEST(ExtentPool, PreservesCleanupOwnershipAndRejectsCorruption) {
  ExtentPoolStorage storage;
  ExtentPoolVm vm{&storage};
  const nalloc_vm_backend backend = extent_pool_backend(vm);
  const nalloc_geometry_layout layout = extent_pool_layout(NALLOC_GEOMETRY_G1);
  nalloc_extent_pool pool{};

  vm.failed_query = true;
  EXPECT_EQ(nalloc_extent_pool_bootstrap(&backend, &layout, &pool).outcome,
            NALLOC_EXTENT_POOL_BOOTSTRAP_FAILED);
  EXPECT_FALSE(nalloc_extent_pool_has_reservation(&pool));
  vm.failed_query = false;

  nalloc_geometry_layout invalid_layout = layout;
  ++invalid_layout.ordinary_chunk_count;
  EXPECT_EQ(
      nalloc_extent_pool_bootstrap(&backend, &invalid_layout, &pool).outcome,
      NALLOC_EXTENT_POOL_BOOTSTRAP_INVALID);
  EXPECT_EQ(vm.reserve_calls.load(std::memory_order_relaxed), 0U);

  vm.failed_reserve_call = 1U;
  EXPECT_EQ(nalloc_extent_pool_bootstrap(&backend, &layout, &pool).outcome,
            NALLOC_EXTENT_POOL_BOOTSTRAP_FAILED);
  EXPECT_FALSE(nalloc_extent_pool_has_reservation(&pool));

  vm.failed_reserve_call = 0U;
  vm.reserve_calls.store(0U, std::memory_order_relaxed);
  vm.failed_commit_call = 1U;
  vm.failed_release_call = 1U;
  const nalloc_extent_pool_status failed =
      nalloc_extent_pool_bootstrap(&backend, &layout, &pool);
  EXPECT_EQ(failed.outcome, NALLOC_EXTENT_POOL_BOOTSTRAP_CLEANUP_REQUIRED);
  EXPECT_EQ(failed.operation_status, NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(pool.state, NALLOC_EXTENT_POOL_CLEANUP);
  EXPECT_TRUE(nalloc_extent_pool_has_reservation(&pool));
  vm.failed_release_call = 0U;
  EXPECT_EQ(nalloc_extent_pool_release(&backend, &pool), NALLOC_VM_OK);

  vm.reserve_calls.store(0U, std::memory_order_relaxed);
  vm.commit_calls.store(0U, std::memory_order_relaxed);
  vm.release_calls.store(0U, std::memory_order_relaxed);
  vm.failed_commit_call = 0U;
  ASSERT_EQ(nalloc_extent_pool_bootstrap(&backend, &layout, &pool).outcome,
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED);
  nalloc_extent_pool_components components{};
  ASSERT_TRUE(nalloc_extent_pool_resolve(&pool, &components));
  nalloc_extent_pool_directory *const corrupt_directory =
      const_cast<nalloc_extent_pool_directory *>(components.directory);
  corrupt_directory->extent_classes[3U].first_group =
      static_cast<std::uint16_t>(
          corrupt_directory->extent_classes[3U].first_group +
          corrupt_directory->extent_classes[3U].group_count);
  EXPECT_FALSE(nalloc_extent_pool_is_canonical(&pool));
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  nalloc_extent_class_group *unchanged =
      reinterpret_cast<nalloc_extent_class_group *>(1U);
  EXPECT_FALSE(nalloc_extent_pool_group_resolve(
      &pool, nalloc_extent_class_id_make(3U), nalloc_extent_group_id_make(0U),
      &unchanged));
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(unchanged), 1U);
  vm.failed_release_call =
      vm.release_calls.load(std::memory_order_relaxed) + 1U;
  EXPECT_EQ(nalloc_extent_pool_release(&backend, &pool),
            NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(pool.state, NALLOC_EXTENT_POOL_CLEANUP);
  vm.failed_release_call = 0U;
  EXPECT_EQ(nalloc_extent_pool_release(&backend, &pool), NALLOC_VM_OK);
}

} // namespace
