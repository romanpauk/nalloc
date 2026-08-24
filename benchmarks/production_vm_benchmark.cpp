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

BENCHMARK(production_vm_reserve_release);
BENCHMARK(production_vm_commit_decommit);
BENCHMARK(production_vm_protect_round_trip);
BENCHMARK(production_vm_lazy_discard);

} // namespace
