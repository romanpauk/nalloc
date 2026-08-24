#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/chunk_claim.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t benchmark_group_base(std::uint32_t group_index) {
  return group_index * NALLOC_CHUNK_CLAIM_CAPACITY;
}

nalloc_chunk_claim_group *reset_group(std::uint32_t group_index) {
  bool initialized = nalloc_test_chunk_claim_group_reset(
      group_index, nalloc_chunk_id_make(benchmark_group_base(group_index)),
      NALLOC_CHUNK_CLAIM_CAPACITY);
  benchmark::DoNotOptimize(initialized);
  return initialized ? nalloc_test_chunk_claim_group(group_index) : nullptr;
}

void chunk_claim_allocate_release(benchmark::State &state) {
  constexpr std::uint32_t group_index = 0U;
  nalloc_chunk_claim_group *const group = reset_group(group_index);
  if (group == nullptr) {
    state.SkipWithError("chunk claim initialization failed");
    return;
  }
  std::uint16_t hint = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    bool claimed = nalloc_chunk_claim_group_try_claim(group, hint, &chunk);
    bool released =
        claimed && nalloc_chunk_claim_group_release_checked(group, chunk);
    benchmark::DoNotOptimize(released);
    hint = static_cast<std::uint16_t>((chunk.value + 1U) %
                                      NALLOC_CHUNK_CLAIM_CAPACITY);
  }
}

void chunk_claim_empty_search(benchmark::State &state) {
  constexpr std::uint32_t group_index = 1U;
  nalloc_chunk_claim_group *const group = reset_group(group_index);
  if (group == nullptr) {
    state.SkipWithError("chunk claim initialization failed");
    return;
  }
  for (std::uint16_t local = 0U; local < NALLOC_CHUNK_CLAIM_CAPACITY; ++local) {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    if (!nalloc_chunk_claim_group_try_claim(group, local, &chunk)) {
      state.SkipWithError("chunk claim exhaustion failed");
      return;
    }
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    bool claimed = nalloc_chunk_claim_group_try_claim(group, 0U, &chunk);
    benchmark::DoNotOptimize(claimed);
  }
}

void chunk_claim_stale_summary_fallback(benchmark::State &state) {
  constexpr std::uint32_t group_index = 2U;
  const std::uint32_t first_chunk = benchmark_group_base(group_index);
  nalloc_chunk_claim_group *const group = reset_group(group_index);
  if (group == nullptr) {
    state.SkipWithError("chunk claim initialization failed");
    return;
  }
  for (std::uint16_t local = 0U; local < NALLOC_CHUNK_CLAIM_CAPACITY; ++local) {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    if (!nalloc_chunk_claim_group_try_claim(group, local, &chunk)) {
      state.SkipWithError("chunk claim exhaustion failed");
      return;
    }
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool returned = nalloc_test_chunk_claim_leaf_only_release(
        group_index, nalloc_chunk_id_make(first_chunk + UINT32_C(197)));
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    bool claimed =
        returned && nalloc_chunk_claim_group_try_claim(group, 0U, &chunk);
    benchmark::DoNotOptimize(claimed);
    benchmark::DoNotOptimize(chunk.value);
  }
}

void chunk_claim_independent_groups(benchmark::State &state) {
  const std::uint32_t group_index =
      UINT32_C(8) + static_cast<std::uint32_t>(state.thread_index());
  nalloc_chunk_claim_group *const group = reset_group(group_index);
  if (group == nullptr) {
    state.SkipWithError("chunk claim initialization failed");
    return;
  }
  std::uint16_t hint = static_cast<std::uint16_t>(state.thread_index() * 31);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    bool claimed = nalloc_chunk_claim_group_try_claim(group, hint, &chunk);
    bool released =
        claimed && nalloc_chunk_claim_group_release_checked(group, chunk);
    benchmark::DoNotOptimize(released);
    hint = static_cast<std::uint16_t>((chunk.value + 1U) %
                                      NALLOC_CHUNK_CLAIM_CAPACITY);
  }
}

nalloc_chunk_claim_group *shared_group() {
  static nalloc_chunk_claim_group *group = reset_group(UINT32_C(32));
  return group;
}

void chunk_claim_shared_group(benchmark::State &state) {
  nalloc_chunk_claim_group *const group = shared_group();
  if (group == nullptr) {
    state.SkipWithError("shared chunk claim initialization failed");
    return;
  }
  std::uint16_t hint = static_cast<std::uint16_t>(state.thread_index() * 31);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    bool claimed = nalloc_chunk_claim_group_try_claim(group, hint, &chunk);
    bool released =
        claimed && nalloc_chunk_claim_group_release_checked(group, chunk);
    benchmark::DoNotOptimize(released);
    hint = static_cast<std::uint16_t>((chunk.value + 1U) %
                                      NALLOC_CHUNK_CLAIM_CAPACITY);
  }
}

BENCHMARK(chunk_claim_allocate_release);
BENCHMARK(chunk_claim_empty_search);
BENCHMARK(chunk_claim_stale_summary_fallback);
BENCHMARK(chunk_claim_independent_groups)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(chunk_claim_shared_group)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);

} // namespace
