#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/page_pool.h"

namespace {

struct PoolFakeVm {
  static constexpr std::size_t max_descriptor_pages = 256U;
  static constexpr std::size_t max_chunk_pages = 8U;
  static constexpr std::size_t large_page_size = std::size_t{64U} * 1024U;

  std::uintptr_t descriptor_base{};
  std::uintptr_t chunk_base{};
  std::size_t page_size{4096U};
  std::size_t descriptor_pages{};
  std::size_t chunk_pages{};
  std::array<bool, max_descriptor_pages> descriptor_committed{};
  std::array<bool, max_chunk_pages> chunk_committed{};
  unsigned int commit_calls{};
  unsigned int decommit_calls{};
  unsigned int failed_commit_call{};
  unsigned int failed_decommit_call{};
};

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool fake_range(PoolFakeVm &fake, std::uintptr_t address, std::size_t bytes,
                bool *&states, std::size_t &first, std::size_t &count) {
  if (bytes == 0U || bytes % fake.page_size != 0U) {
    return false;
  }
  const auto select = [&](std::uintptr_t base, std::size_t page_count,
                          auto &storage) {
    if (address < base || (address - base) % fake.page_size != 0U) {
      return false;
    }
    first = static_cast<std::size_t>((address - base) / fake.page_size);
    count = bytes / fake.page_size;
    if (first > page_count || count > page_count - first) {
      return false;
    }
    states = storage.data();
    return true;
  };
  return select(fake.descriptor_base, fake.descriptor_pages,
                fake.descriptor_committed) ||
         select(fake.chunk_base, fake.chunk_pages, fake.chunk_committed);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_status pool_fake_query(void *context, nalloc_vm_info *info) {
  const auto &fake = *static_cast<PoolFakeVm *>(context);
  *info = {fake.page_size, fake.page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status pool_fake_reserve(void *, std::size_t, std::size_t,
                                   nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status pool_fake_commit(void *context, std::uintptr_t address,
                                  std::size_t bytes) {
  auto &fake = *static_cast<PoolFakeVm *>(context);
  ++fake.commit_calls;
  if (fake.failed_commit_call == fake.commit_calls) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  bool *states = nullptr;
  std::size_t first = 0U;
  std::size_t count = 0U;
  if (!fake_range(fake, address, bytes, states, first, count)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  for (std::size_t index = first; index < first + count; ++index) {
    if (states[index]) {
      return NALLOC_VM_INVALID_ARGUMENT;
    }
  }
  for (std::size_t index = first; index < first + count; ++index) {
    states[index] = true;
  }
  return NALLOC_VM_OK;
}

nalloc_vm_status pool_fake_decommit(void *context, std::uintptr_t address,
                                    std::size_t bytes) {
  auto &fake = *static_cast<PoolFakeVm *>(context);
  ++fake.decommit_calls;
  if (fake.failed_decommit_call == fake.decommit_calls) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  bool *states = nullptr;
  std::size_t first = 0U;
  std::size_t count = 0U;
  if (!fake_range(fake, address, bytes, states, first, count)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  for (std::size_t index = first; index < first + count; ++index) {
    if (!states[index]) {
      return NALLOC_VM_INVALID_ARGUMENT;
    }
  }
  for (std::size_t index = first; index < first + count; ++index) {
    states[index] = false;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status pool_fake_range_unsupported(void *, std::uintptr_t,
                                             std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status pool_fake_protect(void *, std::uintptr_t, std::size_t,
                                   nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status pool_fake_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend make_pool_backend(PoolFakeVm &fake) {
  return {&fake,
          pool_fake_query,
          pool_fake_reserve,
          pool_fake_commit,
          pool_fake_decommit,
          pool_fake_range_unsupported,
          pool_fake_protect,
          pool_fake_release,
          nalloc_vm_unsupported_huge_page};
}

std::uintptr_t aligned_storage_base(std::vector<std::byte> &storage,
                                    std::size_t page_size) {
  std::uintptr_t base = 0U;
  EXPECT_TRUE(nalloc_uintptr_try_align_up(
      reinterpret_cast<std::uintptr_t>(storage.data()), page_size, &base));
  return base;
}

class PagePoolTest : public testing::Test {
protected:
  void configure(std::size_t page_size = 4096U,
                 std::uint32_t page_count = 256U * NALLOC_CHUNK_PAGES) {
    const std::uint32_t chunk_count =
        page_count / NALLOC_CHUNK_PAGES +
        (page_count % NALLOC_CHUNK_PAGES != 0U ? 1U : 0U);
    std::size_t shard_stride = 0U;
    ASSERT_TRUE(nalloc_geometry_chunk_shard_stride(page_size, &shard_stride));
    const std::size_t shard_count = (static_cast<std::size_t>(chunk_count) +
                                     NALLOC_CHUNK_DIRECTORY_CAPACITY - 1U) /
                                    NALLOC_CHUNK_DIRECTORY_CAPACITY;
    const std::size_t chunk_bytes = shard_count * shard_stride;
    const std::size_t descriptor_logical =
        static_cast<std::size_t>(page_count) * NALLOC_DESCRIPTOR_BYTES;
    std::size_t descriptor_bytes = 0U;
    ASSERT_TRUE(nalloc_size_try_align_up(descriptor_logical, page_size,
                                         &descriptor_bytes));

    descriptor_storage.assign(descriptor_bytes + page_size, std::byte{});
    chunk_storage.assign(chunk_bytes + page_size, std::byte{});
    const std::uintptr_t descriptor_base =
        aligned_storage_base(descriptor_storage, page_size);
    const std::uintptr_t chunk_base =
        aligned_storage_base(chunk_storage, page_size);
    unsigned int page_shift = 0U;
    ASSERT_TRUE(nalloc_page_shift_from_size(page_size, &page_shift));

    layout = {};
    layout.page_size = page_size;
    layout.geometry.user_base = UINT64_C(0x100000000);
    layout.geometry.descriptor_base = descriptor_base;
    layout.geometry.window_bytes =
        static_cast<std::uintptr_t>(page_count) * page_size;
    layout.geometry.descriptor_bytes = descriptor_logical;
    layout.geometry.page_count = page_count;
    layout.geometry.chunk_count = chunk_count;
    layout.geometry.page_shift = page_shift;
    layout.geometry.profile = NALLOC_GEOMETRY_G1;
    layout.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = descriptor_base;
    layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] = chunk_base;
    layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = descriptor_bytes;
    layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = chunk_bytes;

    fake = {};
    fake.descriptor_base = descriptor_base;
    fake.chunk_base = chunk_base;
    fake.page_size = page_size;
    fake.descriptor_pages = descriptor_bytes / page_size;
    fake.chunk_pages = chunk_bytes / page_size;
    ASSERT_LE(fake.descriptor_pages, fake.max_descriptor_pages);
    ASSERT_LE(fake.chunk_pages, fake.max_chunk_pages);
    backend = make_pool_backend(fake);
    shard = {};
  }

  void initialize(std::uint16_t chunk_count = 256U) {
    ASSERT_TRUE(nalloc_page_pool_shard_initialize(
        &shard, &layout, nalloc_chunk_id_make(0U), chunk_count));
  }

  std::vector<std::byte> descriptor_storage;
  std::vector<std::byte> chunk_storage;
  PoolFakeVm fake;
  nalloc_vm_backend backend{};
  nalloc_geometry_layout layout{};
  nalloc_page_pool_shard shard{};
};

TEST_F(PagePoolTest,
       UsesBoundedCacheLineSeparatedShardAndPaddedRecordGeometry) {
  configure();
  initialize();
  EXPECT_EQ(sizeof(shard), NALLOC_PAGE_POOL_SHARD_BYTES);
  EXPECT_EQ(alignof(nalloc_page_pool_shard), NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&shard) % NALLOC_CACHE_LINE_BYTES,
            0U);
  EXPECT_EQ(sizeof(shard) / NALLOC_CHUNK_DIRECTORY_CAPACITY, 3U);
  EXPECT_TRUE(nalloc_page_pool_shard_atomics_are_lock_free(&shard));

  std::size_t stride = 0U;
  ASSERT_TRUE(nalloc_geometry_chunk_shard_stride(4096U, &stride));
  EXPECT_EQ(stride, 32U * 1024U);
  ASSERT_TRUE(
      nalloc_geometry_chunk_shard_stride(PoolFakeVm::large_page_size, &stride));
  EXPECT_EQ(stride, PoolFakeVm::large_page_size);

  configure(PoolFakeVm::large_page_size, 512U * NALLOC_CHUNK_PAGES);
  std::uintptr_t first = 0U;
  std::uintptr_t last = 0U;
  std::uintptr_t next = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_try_chunk_record(
      &layout, nalloc_chunk_id_make(0U), &first));
  ASSERT_TRUE(nalloc_geometry_layout_try_chunk_record(
      &layout, nalloc_chunk_id_make(255U), &last));
  ASSERT_TRUE(nalloc_geometry_layout_try_chunk_record(
      &layout, nalloc_chunk_id_make(256U), &next));
  EXPECT_EQ(last, first + 255U * NALLOC_GEOMETRY_CHUNK_RECORD_BYTES);
  EXPECT_EQ(next, first + PoolFakeVm::large_page_size);
}

TEST_F(PagePoolTest, OpensLazilyReusesDenseChunksAndReconcilesSnapshot) {
  configure();
  initialize();
  EXPECT_TRUE(nalloc_page_pool_shard_is_canonical(&shard, &layout));

  nalloc_page_id page = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout, 7U,
                                                  &page),
            NALLOC_VM_OK);
  EXPECT_EQ(page.value, 0U);
  EXPECT_EQ(fake.commit_calls, 2U);
  ASSERT_TRUE(
      nalloc_page_pool_shard_try_release_range(&shard, &layout, page, 7U));

  nalloc_page_id whole = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout,
                                                  NALLOC_CHUNK_PAGES, &whole),
            NALLOC_VM_OK);
  EXPECT_EQ(whole.value, 0U);
  nalloc_page_id second = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout, 1U,
                                                  &second),
            NALLOC_VM_OK);
  EXPECT_EQ(second.value, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(fake.commit_calls, 3U);

  nalloc_page_pool_shard_snapshot snapshot{};
  ASSERT_TRUE(nalloc_page_pool_shard_snapshot_read(&shard, &layout, &snapshot));
  EXPECT_EQ(snapshot.open_chunks, 2U);
  EXPECT_EQ(snapshot.committed_chunk_record_pages, 1U);
  EXPECT_EQ(snapshot.committed_descriptor_pages, 2U);
  EXPECT_EQ(snapshot.allocated_pages, NALLOC_CHUNK_PAGES + 1U);
  EXPECT_EQ(snapshot.available_pages, NALLOC_CHUNK_PAGES - 1U);
  EXPECT_EQ(snapshot.committed_metadata_bytes, 3U * layout.page_size);
  EXPECT_TRUE(nalloc_page_pool_shard_is_canonical(&shard, &layout));
}

TEST_F(PagePoolTest, RollsBackEveryFallibleMetadataCommit) {
  configure();
  initialize();
  fake.failed_commit_call = 1U;
  nalloc_page_id output = nalloc_page_id_make(123U);
  EXPECT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout, 1U,
                                                  &output),
            NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(output.value, 123U);
  EXPECT_EQ(fake.decommit_calls, 0U);

  configure();
  initialize();
  fake.failed_commit_call = 2U;
  output = nalloc_page_id_make(456U);
  EXPECT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout, 1U,
                                                  &output),
            NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(output.value, 456U);
  EXPECT_EQ(fake.decommit_calls, 1U);
  nalloc_page_pool_shard_snapshot snapshot{};
  ASSERT_TRUE(nalloc_page_pool_shard_snapshot_read(&shard, &layout, &snapshot));
  EXPECT_EQ(snapshot.open_chunks, 0U);
  EXPECT_EQ(snapshot.committed_metadata_bytes, 0U);

  configure();
  initialize();
  fake.failed_commit_call = 2U;
  fake.failed_decommit_call = 1U;
  EXPECT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout, 1U,
                                                  &output),
            NALLOC_VM_SYSTEM_ERROR);
  ASSERT_TRUE(nalloc_page_pool_shard_snapshot_read(&shard, &layout, &snapshot));
  EXPECT_EQ(snapshot.open_chunks, 0U);
  EXPECT_EQ(snapshot.committed_chunk_record_pages, 1U);
  EXPECT_EQ(snapshot.committed_descriptor_pages, 0U);
  EXPECT_EQ(snapshot.committed_metadata_bytes, layout.page_size);

  fake.failed_commit_call = 0U;
  fake.failed_decommit_call = 0U;
  ASSERT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout, 1U,
                                                  &output),
            NALLOC_VM_OK);
  EXPECT_EQ(output.value, 0U);
  EXPECT_EQ(fake.commit_calls, 3U);
  EXPECT_TRUE(nalloc_page_pool_shard_is_canonical(&shard, &layout));
}

TEST_F(PagePoolTest, HandlesLargeNativePagesAndFinalPartialChunk) {
  configure(PoolFakeVm::large_page_size);
  initialize();
  nalloc_page_id first = nalloc_page_id_invalid();
  nalloc_page_id second = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout,
                                                  NALLOC_CHUNK_PAGES, &first),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout,
                                                  NALLOC_CHUNK_PAGES, &second),
            NALLOC_VM_OK);
  EXPECT_EQ(first.value, 0U);
  EXPECT_EQ(second.value, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(fake.commit_calls, 2U);

  configure(4096U, NALLOC_CHUNK_PAGES + 137U);
  initialize(2U);
  ASSERT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout,
                                                  NALLOC_CHUNK_PAGES, &first),
            NALLOC_VM_OK);
  second = nalloc_page_id_make(999U);
  EXPECT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout,
                                                  138U, &second),
            NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(second.value, 999U);
  ASSERT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout,
                                                  137U, &second),
            NALLOC_VM_OK);
  EXPECT_EQ(second.value, NALLOC_CHUNK_PAGES);
}

struct LiveRun {
  std::uint32_t first;
  std::uint16_t count;
};

TEST_F(PagePoolTest, MatchesIndependentRandomDensityAndRunModel) {
  constexpr std::uint16_t chunk_count = 8U;
  configure(4096U, chunk_count * NALLOC_CHUNK_PAGES);
  initialize(chunk_count);
  std::array<std::array<bool, NALLOC_CHUNK_PAGES>, chunk_count> free{};
  std::array<bool, chunk_count> open{};
  for (auto &chunk : free) {
    chunk.fill(true);
  }
  std::vector<LiveRun> live;
  std::uint32_t random = UINT32_C(0x6d2b79f5);

  const auto next_random = [&]() {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    return random;
  };
  const auto free_count = [&](std::uint16_t chunk) {
    return static_cast<std::uint16_t>(
        std::count(free[chunk].begin(), free[chunk].end(), true));
  };
  const auto find_run = [&](std::uint16_t chunk, std::uint16_t count) {
    std::uint16_t carried = 0U;
    for (std::uint16_t page = 0U; page < NALLOC_CHUNK_PAGES; ++page) {
      carried =
          free[chunk][page] ? static_cast<std::uint16_t>(carried + 1U) : 0U;
      if (carried == count) {
        return static_cast<std::uint16_t>(page + 1U - count);
      }
    }
    return static_cast<std::uint16_t>(UINT16_MAX);
  };

  for (std::size_t operation = 0U; operation < 5000U; ++operation) {
    const std::uint32_t value = next_random();
    if (!live.empty() && (value & 3U) == 0U) {
      const std::size_t index = value % live.size();
      const LiveRun run = live[index];
      ASSERT_TRUE(nalloc_page_pool_shard_try_release_range(
          &shard, &layout, nalloc_page_id_make(run.first), run.count));
      const std::uint16_t chunk =
          static_cast<std::uint16_t>(run.first / NALLOC_CHUNK_PAGES);
      const std::uint16_t local =
          static_cast<std::uint16_t>(run.first % NALLOC_CHUNK_PAGES);
      for (std::uint16_t page = local; page < local + run.count; ++page) {
        ASSERT_FALSE(free[chunk][page]);
        free[chunk][page] = true;
      }
      live[index] = live.back();
      live.pop_back();
    } else {
      const std::uint16_t count =
          static_cast<std::uint16_t>((value >> 8U) % 32U + 1U);
      std::uint16_t expected_chunk = UINT16_MAX;
      std::uint16_t expected_page = UINT16_MAX;
      for (std::uint16_t chunk = 0U; chunk < chunk_count; ++chunk) {
        const std::uint16_t available = free_count(chunk);
        const std::uint16_t candidate = find_run(chunk, count);
        if (open[chunk] && available != 0U && available != NALLOC_CHUNK_PAGES &&
            candidate != UINT16_MAX) {
          expected_chunk = chunk;
          expected_page = candidate;
          break;
        }
      }
      if (expected_chunk == UINT16_MAX) {
        for (std::uint16_t chunk = 0U; chunk < chunk_count; ++chunk) {
          if (open[chunk] && free_count(chunk) == NALLOC_CHUNK_PAGES) {
            expected_chunk = chunk;
            expected_page = 0U;
            break;
          }
        }
      }
      if (expected_chunk == UINT16_MAX) {
        for (std::uint16_t chunk = 0U; chunk < chunk_count; ++chunk) {
          if (!open[chunk]) {
            expected_chunk = chunk;
            expected_page = 0U;
            open[chunk] = true;
            break;
          }
        }
      }

      nalloc_page_id allocated = nalloc_page_id_invalid();
      const nalloc_vm_status status = nalloc_page_pool_shard_allocate_range(
          &shard, &backend, &layout, count, &allocated);
      ASSERT_EQ(status, expected_chunk == UINT16_MAX ? NALLOC_VM_OUT_OF_MEMORY
                                                     : NALLOC_VM_OK);
      if (status == NALLOC_VM_OK) {
        const std::uint32_t expected =
            static_cast<std::uint32_t>(expected_chunk) * NALLOC_CHUNK_PAGES +
            expected_page;
        ASSERT_EQ(allocated.value, expected);
        for (std::uint16_t page = expected_page; page < expected_page + count;
             ++page) {
          ASSERT_TRUE(free[expected_chunk][page]);
          free[expected_chunk][page] = false;
        }
        live.push_back({allocated.value, count});
      }
    }
    nalloc_page_pool_shard_snapshot snapshot{};
    ASSERT_TRUE(
        nalloc_page_pool_shard_snapshot_read(&shard, &layout, &snapshot));
    std::uint32_t live_pages = 0U;
    for (const LiveRun run : live) {
      live_pages += run.count;
    }
    ASSERT_EQ(snapshot.allocated_pages, live_pages);
  }
}

TEST_F(PagePoolTest, SerializesConcurrentAllocationAndCrossThreadRelease) {
  constexpr std::size_t thread_count = 8U;
  constexpr std::size_t pages_per_thread = 100U;
  configure(4096U, 8U * NALLOC_CHUNK_PAGES);
  initialize(8U);
  std::array<std::array<nalloc_page_id, pages_per_thread>, thread_count>
      pages{};
  std::atomic<bool> start{false};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      while (!start.load(std::memory_order_acquire)) {
      }
      for (nalloc_page_id &page : pages[thread]) {
        EXPECT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend,
                                                        &layout, 1U, &page),
                  NALLOC_VM_OK);
      }
    });
  }
  start.store(true, std::memory_order_release);
  for (std::thread &thread : threads) {
    thread.join();
  }

  std::vector<std::uint32_t> ids;
  ids.reserve(thread_count * pages_per_thread);
  for (const auto &thread_pages : pages) {
    for (const nalloc_page_id page : thread_pages) {
      ids.push_back(page.value);
    }
  }
  std::sort(ids.begin(), ids.end());
  EXPECT_EQ(std::adjacent_find(ids.begin(), ids.end()), ids.end());

  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      const std::size_t source = (thread + 1U) % thread_count;
      for (const nalloc_page_id page : pages[source]) {
        EXPECT_TRUE(nalloc_page_pool_shard_try_release_range(&shard, &layout,
                                                             page, 1U));
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  nalloc_page_pool_shard_snapshot snapshot{};
  ASSERT_TRUE(nalloc_page_pool_shard_snapshot_read(&shard, &layout, &snapshot));
  EXPECT_EQ(snapshot.allocated_pages, 0U);
  EXPECT_EQ(snapshot.available_pages, 2U * NALLOC_CHUNK_PAGES);
  EXPECT_TRUE(nalloc_page_pool_shard_is_canonical(&shard, &layout));
}

TEST_F(PagePoolTest, RejectsInvalidShardAndRunBoundariesWithoutMutation) {
  configure();
  EXPECT_FALSE(nalloc_page_pool_shard_initialize(&shard, &layout,
                                                 nalloc_chunk_id_make(1U), 1U));
  initialize(2U);
  nalloc_page_id output = nalloc_page_id_make(77U);
  EXPECT_EQ(nalloc_page_pool_shard_allocate_range(&shard, &backend, &layout, 0U,
                                                  &output),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(output.value, 77U);
  EXPECT_FALSE(nalloc_page_pool_shard_try_release_range(
      &shard, &layout, nalloc_page_id_make(0U), 1U));
  EXPECT_EQ(fake.commit_calls, 0U);
  EXPECT_TRUE(nalloc_page_pool_shard_is_canonical(&shard, &layout));

  nalloc_geometry_layout mismatched = layout;
  ++mismatched.geometry.page_shift;
  nalloc_page_pool_shard other{};
  EXPECT_FALSE(nalloc_page_pool_shard_initialize(&other, &mismatched,
                                                 nalloc_chunk_id_make(0U), 2U));
}

TEST(PagePoolPlatform, CommitsOnlyExternalMetadataForTheFirstRun) {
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

  nalloc_page_pool_shard shard{};
  if (!nalloc_page_pool_shard_initialize(&shard, &layout,
                                         nalloc_chunk_id_make(0U),
                                         NALLOC_CHUNK_DIRECTORY_CAPACITY)) {
    ADD_FAILURE() << "page-pool shard initialization failed";
    EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
    return;
  }
  nalloc_page_id first = nalloc_page_id_invalid();
  const nalloc_vm_status allocation = nalloc_page_pool_shard_allocate_range(
      &shard, backend, &layout, 7U, &first);
  EXPECT_EQ(allocation, NALLOC_VM_OK);
  if (allocation != NALLOC_VM_OK) {
    EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
    return;
  }
  EXPECT_EQ(first.value, 0U);
  uintptr_t descriptor_address = 0U;
  if (nalloc_geometry_try_descriptor(&layout.geometry, first,
                                     &descriptor_address)) {
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const auto *descriptor =
        reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
    // NOLINTEND(performance-no-int-to-ptr)
    EXPECT_EQ(nalloc_page_descriptor_kind(*descriptor),
              NALLOC_PAGE_KIND_UNUSED);
  } else {
    ADD_FAILURE() << "descriptor reconstruction failed";
  }
  EXPECT_TRUE(
      nalloc_page_pool_shard_try_release_range(&shard, &layout, first, 7U));
  EXPECT_TRUE(nalloc_page_pool_shard_is_canonical(&shard, &layout));
  EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
}

} // namespace
