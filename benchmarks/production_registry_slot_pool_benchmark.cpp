#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/registry_slot_pool.h"
#include "test-support/registry_slot_pools.h"

namespace {

void registry_slot_pool_acquire_release(benchmark::State &state) {
  static nalloc_registry_slot_pool *const pool = [] {
    if (!nalloc_test_registry_slot_pool_reset(
            0U, 0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX)) {
      return static_cast<nalloc_registry_slot_pool *>(nullptr);
    }
    return nalloc_test_registry_slot_pool(0U);
  }();
  if (pool == nullptr) {
    state.SkipWithError("registry-slot-pool setup failed");
    return;
  }
  const std::uint16_t start = static_cast<std::uint16_t>(
      (static_cast<std::uint64_t>(state.thread_index()) * 509U) %
      NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_slot_id slot = nalloc_slot_id_invalid();
    bool succeeded =
        nalloc_registry_slot_pool_try_acquire(pool, start, &slot) ==
            NALLOC_REGISTRY_SLOT_POOL_ACQUIRED &&
        nalloc_registry_slot_pool_release_checked(pool, slot);
    benchmark::DoNotOptimize(succeeded);
  }
}

void registry_slot_pool_empty_ceiling_scan(benchmark::State &state) {
  nalloc_registry_slot_pool *const pool = nalloc_test_registry_slot_pool(1U);
  if (!nalloc_test_registry_slot_pool_reset(
          1U, 0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX) ||
      pool == nullptr) {
    state.SkipWithError("registry-slot-pool setup failed");
    return;
  }
  for (std::uint8_t word = 0U; word < NALLOC_REGISTRY_SLOT_POOL_WORDS; ++word) {
    if (!nalloc_test_registry_slot_pool_force_word(1U, word, 0U)) {
      state.SkipWithError("registry-slot-pool setup failed");
      return;
    }
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_slot_id slot = nalloc_slot_id_invalid();
    bool unavailable =
        nalloc_registry_slot_pool_try_acquire(pool, 2048U, &slot) ==
        NALLOC_REGISTRY_SLOT_POOL_UNAVAILABLE;
    benchmark::DoNotOptimize(unavailable);
  }
}

BENCHMARK(registry_slot_pool_acquire_release)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(registry_slot_pool_empty_ceiling_scan);

} // namespace
