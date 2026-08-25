#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/vm.h"

namespace {

void production_vm_reserve_release(benchmark::State &state) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_vm_info info{};
  if (nalloc_vm_query(backend, &info) != NALLOC_VM_OK) {
    state.SkipWithError("VM query failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_vm_region region{};
    const nalloc_vm_status reserve_status = nalloc_vm_reserve(
        backend, info.page_size * 512U, info.page_size * 512U, &region);
    if (reserve_status != NALLOC_VM_OK ||
        nalloc_vm_release(backend, &region) != NALLOC_VM_OK) {
      state.SkipWithError("VM reserve/release failed");
      break;
    }
  }
}

void production_vm_commit_decommit(benchmark::State &state) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_vm_info info{};
  nalloc_vm_region region{};
  if (nalloc_vm_query(backend, &info) != NALLOC_VM_OK ||
      nalloc_vm_reserve(backend, info.page_size, info.page_size, &region) !=
          NALLOC_VM_OK) {
    state.SkipWithError("VM setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    if (nalloc_vm_commit(backend, region.base, region.bytes) != NALLOC_VM_OK ||
        nalloc_vm_decommit(backend, region.base, region.bytes) !=
            NALLOC_VM_OK) {
      state.SkipWithError("VM commit/decommit failed");
      break;
    }
  }
  if (nalloc_vm_release(backend, &region) != NALLOC_VM_OK) {
    state.SkipWithError("VM release failed");
  }
}

void production_vm_protect_round_trip(benchmark::State &state) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_vm_info info{};
  nalloc_vm_region region{};
  if (nalloc_vm_query(backend, &info) != NALLOC_VM_OK ||
      nalloc_vm_reserve(backend, info.page_size, info.page_size, &region) !=
          NALLOC_VM_OK) {
    state.SkipWithError("VM setup failed");
    return;
  }
  if (nalloc_vm_commit(backend, region.base, region.bytes) != NALLOC_VM_OK) {
    (void)nalloc_vm_release(backend, &region);
    state.SkipWithError("VM commit failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    if (nalloc_vm_protect(backend, region.base, region.bytes,
                          NALLOC_VM_ACCESS_READ) != NALLOC_VM_OK ||
        nalloc_vm_protect(backend, region.base, region.bytes,
                          NALLOC_VM_ACCESS_READ_WRITE) != NALLOC_VM_OK) {
      state.SkipWithError("VM protect failed");
      break;
    }
  }
  if (nalloc_vm_release(backend, &region) != NALLOC_VM_OK) {
    state.SkipWithError("VM release failed");
  }
}

void production_vm_lazy_discard(benchmark::State &state) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_vm_info info{};
  nalloc_vm_region region{};
  if (nalloc_vm_query(backend, &info) != NALLOC_VM_OK ||
      (info.capabilities & NALLOC_VM_CAP_LAZY_DISCARD) == 0U) {
    state.SkipWithError("VM lazy discard is unavailable");
    return;
  }
  if (nalloc_vm_reserve(backend, info.page_size, info.page_size, &region) !=
      NALLOC_VM_OK) {
    state.SkipWithError("VM setup failed");
    return;
  }
  if (nalloc_vm_commit(backend, region.base, region.bytes) != NALLOC_VM_OK) {
    (void)nalloc_vm_release(backend, &region);
    state.SkipWithError("VM commit failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    if (nalloc_vm_discard(backend, region.base, region.bytes) != NALLOC_VM_OK) {
      state.SkipWithError("VM lazy discard failed");
      break;
    }
  }
  if (nalloc_vm_release(backend, &region) != NALLOC_VM_OK) {
    state.SkipWithError("VM release failed");
  }
}

void production_vm_huge_page_range(benchmark::State &state) {
  constexpr std::size_t huge = 2U * std::size_t{1024U} * 1024U;
  std::uintptr_t address = UINT32_C(0x101000);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_vm_region interior{};
    bool selected =
        nalloc_vm_huge_page_range_checked(address, 5U * huge, huge, &interior);
    benchmark::DoNotOptimize(selected);
    benchmark::DoNotOptimize(interior.base);
    address += 4096U;
    if (address >= UINT32_C(0x200000)) {
      address = UINT32_C(0x101000);
    }
  }
}

void production_vm_huge_page_advice(benchmark::State &state) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_vm_info info{};
  nalloc_vm_region region{};
  if (nalloc_vm_query(backend, &info) != NALLOC_VM_OK ||
      (info.capabilities & NALLOC_VM_CAP_HUGE_PAGE_ADVISE) == 0U ||
      nalloc_vm_reserve(backend, info.huge_page_size, info.huge_page_size,
                        &region) != NALLOC_VM_OK ||
      nalloc_vm_commit(backend, region.base, region.bytes) != NALLOC_VM_OK) {
    if (region.base != 0U) {
      benchmark::DoNotOptimize(nalloc_vm_release(backend, &region));
    }
    state.SkipWithError("VM huge-page advice is unavailable");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    if (nalloc_vm_advise_huge(backend, region.base, region.bytes,
                              NALLOC_VM_HUGE_PAGE_PREFER) != NALLOC_VM_OK) {
      state.SkipWithError("VM huge-page advice failed");
      break;
    }
  }
  if (nalloc_vm_release(backend, &region) != NALLOC_VM_OK) {
    state.SkipWithError("VM release failed");
  }
}

BENCHMARK(production_vm_reserve_release);
BENCHMARK(production_vm_commit_decommit);
BENCHMARK(production_vm_protect_round_trip);
BENCHMARK(production_vm_lazy_discard);
BENCHMARK(production_vm_huge_page_range);
BENCHMARK(production_vm_huge_page_advice);

} // namespace
