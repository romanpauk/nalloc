#include <cstddef>
#include <cstdint>
#include <vector>

#include <benchmark/benchmark.h>

#include "nalloc/internal/page_pool.h"

namespace {

nalloc_vm_status benchmark_query(void *, nalloc_vm_info *info) {
  *info = {4096U, 4096U, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status benchmark_reserve(void *, std::size_t, std::size_t,
                                   nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status benchmark_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_OK;
}

nalloc_vm_status benchmark_protect(void *, std::uintptr_t, std::size_t,
                                   nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status benchmark_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

std::uintptr_t align_base(std::vector<std::byte> &storage,
                          std::size_t alignment) {
  std::uintptr_t result = 0U;
  if (!nalloc_uintptr_align_up_checked(
          reinterpret_cast<std::uintptr_t>(storage.data()), alignment,
          &result)) {
    return 0U;
  }
  return result;
}

class BenchmarkPagePool {
public:
  static constexpr std::size_t page_size = 4096U;
  static constexpr std::uint16_t chunk_count = 8U;
  static constexpr std::uint32_t page_count = chunk_count * NALLOC_CHUNK_PAGES;

  bool initialize(bool warm) {
    constexpr std::size_t descriptor_bytes =
        page_count * NALLOC_DESCRIPTOR_BYTES;
    std::size_t chunk_bytes = 0U;
    if (!nalloc_geometry_chunk_shard_stride(page_size, &chunk_bytes)) {
      return false;
    }
    descriptors_.assign(descriptor_bytes + page_size, std::byte{});
    chunks_.assign(chunk_bytes + page_size, std::byte{});
    const std::uintptr_t descriptor_base = align_base(descriptors_, page_size);
    const std::uintptr_t chunk_base = align_base(chunks_, page_size);
    if (descriptor_base == 0U || chunk_base == 0U) {
      return false;
    }
    layout_ = {};
    layout_.page_size = page_size;
    layout_.geometry.user_base = UINT64_C(0x100000000);
    layout_.geometry.descriptor_base = descriptor_base;
    layout_.geometry.window_bytes =
        static_cast<std::uintptr_t>(page_count) * page_size;
    layout_.geometry.descriptor_bytes = descriptor_bytes;
    layout_.geometry.page_count = page_count;
    layout_.geometry.chunk_count = chunk_count;
    layout_.geometry.page_shift = 12U;
    layout_.geometry.profile = NALLOC_GEOMETRY_G1;
    layout_.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = descriptor_base;
    layout_.bases[NALLOC_GEOMETRY_REGION_CHUNK] = chunk_base;
    layout_.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = descriptor_bytes;
    layout_.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = chunk_bytes;
    backend_ = {
        nullptr,           benchmark_query,   benchmark_reserve,
        benchmark_range,   benchmark_range,   benchmark_range,
        benchmark_protect, benchmark_release, nalloc_vm_unsupported_huge_page};
    if (!nalloc_page_pool_shard_initialize(
            &shard_, &layout_, nalloc_chunk_id_make(0U), chunk_count)) {
      return false;
    }
    if (warm) {
      nalloc_page_id page = nalloc_page_id_invalid();
      return nalloc_page_pool_shard_allocate_run(&shard_, &backend_, &layout_,
                                                 1U, &page) == NALLOC_VM_OK &&
             nalloc_page_pool_shard_release_run_checked(&shard_, &layout_, page,
                                                        1U);
    }
    return true;
  }

  bool allocate_release(std::uint16_t count) {
    nalloc_page_id page = nalloc_page_id_invalid();
    return nalloc_page_pool_shard_allocate_run(&shard_, &backend_, &layout_,
                                               count, &page) == NALLOC_VM_OK &&
           nalloc_page_pool_shard_release_run_checked(&shard_, &layout_, page,
                                                      count);
  }

  nalloc_page_pool_shard &shard() { return shard_; }
  const nalloc_vm_backend &backend() const { return backend_; }
  const nalloc_geometry_layout &layout() const { return layout_; }

private:
  std::vector<std::byte> descriptors_;
  std::vector<std::byte> chunks_;
  nalloc_geometry_layout layout_{};
  nalloc_vm_backend backend_{};
  nalloc_page_pool_shard shard_{};
};

void page_pool_warm_allocate_release(benchmark::State &state) {
  BenchmarkPagePool pool;
  if (!pool.initialize(true)) {
    state.SkipWithError("page-pool initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool result = pool.allocate_release(1U);
    benchmark::DoNotOptimize(result);
  }
}

void page_pool_warm_run_32_allocate_release(benchmark::State &state) {
  BenchmarkPagePool pool;
  if (!pool.initialize(true)) {
    state.SkipWithError("page-pool initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool result = pool.allocate_release(32U);
    benchmark::DoNotOptimize(result);
  }
}

void page_pool_first_open_synthetic_vm(benchmark::State &state) {
  BenchmarkPagePool pool;
  if (!pool.initialize(false)) {
    state.SkipWithError("page-pool initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    const bool initialized = nalloc_page_pool_shard_initialize(
        &pool.shard(), &pool.layout(), nalloc_chunk_id_make(0U),
        BenchmarkPagePool::chunk_count);
    state.ResumeTiming();
    nalloc_page_id page = nalloc_page_id_invalid();
    nalloc_vm_status status = initialized ? nalloc_page_pool_shard_allocate_run(
                                                &pool.shard(), &pool.backend(),
                                                &pool.layout(), 1U, &page)
                                          : NALLOC_VM_SYSTEM_ERROR;
    benchmark::DoNotOptimize(status);
    benchmark::DoNotOptimize(page.value);
  }
}

void page_pool_first_open_platform_vm(benchmark::State &state) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  if (nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout) !=
      NALLOC_VM_OK) {
    state.SkipWithError("platform geometry bootstrap failed");
    return;
  }
  nalloc_page_pool_shard shard{};
  uintptr_t record_page = 0U;
  nalloc_page_id first_geometry_page = nalloc_page_id_invalid();
  uintptr_t descriptor_page = 0U;
  if (!nalloc_geometry_layout_chunk_record_checked(
          &layout, nalloc_chunk_id_make(0U), &record_page) ||
      !nalloc_geometry_chunk_first_page_checked(
          &layout.geometry, nalloc_chunk_id_make(0U), &first_geometry_page) ||
      !nalloc_geometry_descriptor_checked(&layout.geometry, first_geometry_page,
                                          &descriptor_page)) {
    state.SkipWithError("platform metadata address reconstruction failed");
    static_cast<void>(nalloc_geometry_layout_release(backend, &layout));
    return;
  }

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    const bool initialized = nalloc_page_pool_shard_initialize(
        &shard, &layout, nalloc_chunk_id_make(0U),
        NALLOC_CHUNK_DIRECTORY_CAPACITY);
    state.ResumeTiming();
    nalloc_page_id page = nalloc_page_id_invalid();
    nalloc_vm_status status =
        initialized ? nalloc_page_pool_shard_allocate_run(&shard, backend,
                                                          &layout, 1U, &page)
                    : NALLOC_VM_SYSTEM_ERROR;
    benchmark::DoNotOptimize(status);
    benchmark::DoNotOptimize(page.value);
    state.PauseTiming();
    const bool unpublished = nalloc_page_pool_shard_initialize(
        &shard, &layout, nalloc_chunk_id_make(0U),
        NALLOC_CHUNK_DIRECTORY_CAPACITY);
    const nalloc_vm_status descriptor_status =
        status == NALLOC_VM_OK
            ? nalloc_vm_decommit(backend, descriptor_page, layout.page_size)
            : NALLOC_VM_OK;
    const nalloc_vm_status record_status =
        status == NALLOC_VM_OK
            ? nalloc_vm_decommit(backend, record_page, layout.page_size)
            : NALLOC_VM_OK;
    state.ResumeTiming();
    if (status != NALLOC_VM_OK || !unpublished ||
        descriptor_status != NALLOC_VM_OK || record_status != NALLOC_VM_OK) {
      state.SkipWithError("platform first-open transaction failed");
      break;
    }
  }
  if (nalloc_geometry_layout_release(backend, &layout) != NALLOC_VM_OK) {
    state.SkipWithError("platform geometry release failed");
  }
}

void page_pool_independent_shard_allocate_release(benchmark::State &state) {
  BenchmarkPagePool pool;
  if (!pool.initialize(true)) {
    state.SkipWithError("page-pool initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool result = pool.allocate_release(1U);
    benchmark::DoNotOptimize(result);
  }
}

BenchmarkPagePool &shared_pool() {
  static BenchmarkPagePool pool;
  static bool initialized = pool.initialize(true);
  benchmark::DoNotOptimize(initialized);
  return pool;
}

void page_pool_shared_shard_allocate_release(benchmark::State &state) {
  BenchmarkPagePool &pool = shared_pool();
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool result = pool.allocate_release(1U);
    benchmark::DoNotOptimize(result);
  }
}

BENCHMARK(page_pool_warm_allocate_release);
BENCHMARK(page_pool_warm_run_32_allocate_release);
BENCHMARK(page_pool_first_open_synthetic_vm);
BENCHMARK(page_pool_first_open_platform_vm);
BENCHMARK(page_pool_independent_shard_allocate_release)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(page_pool_shared_shard_allocate_release)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);

} // namespace
