#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/large_zone.h"
#include "test-support/large_zone_groups.h"

namespace {

nalloc_large_zone_group *reset_group(std::uint32_t fixture) {
  bool initialized = nalloc_test_large_zone_group_reset(
      fixture, nalloc_large_zone_id_make(8U),
      nalloc_chunk_id_make((fixture + 1U) * 1024U),
      NALLOC_LARGE_ZONE_GROUP_CAPACITY);
  benchmark::DoNotOptimize(initialized);
  return initialized ? nalloc_test_large_zone_group(fixture) : nullptr;
}

void large_zone_map(benchmark::State &state) {
  constexpr std::size_t minimum = 256U * std::size_t{1024U};
  constexpr std::size_t maximum = NALLOC_LARGE_ZONE_MAX_BYTES;
  std::size_t size = minimum;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto zone = nalloc_large_zone_id_invalid();
    bool mapped = nalloc_large_zone_map_checked(size, 4096U, &zone);
    benchmark::DoNotOptimize(mapped);
    benchmark::DoNotOptimize(zone.value);
    size += 4096U;
    if (size > maximum) {
      size = minimum;
    }
  }
}

void large_zone_claim_release(benchmark::State &state) {
  nalloc_large_zone_group *const group = reset_group(0U);
  if (group == nullptr) {
    state.SkipWithError("large-zone initialization failed");
    return;
  }
  auto hint = nalloc_extent_id_make(0U);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent = nalloc_extent_id_invalid();
    auto page = nalloc_page_id_invalid();
    bool claimed =
        nalloc_large_zone_group_try_claim(group, hint, &extent, &page);
    bool released =
        claimed && nalloc_large_zone_group_release_checked(group, page);
    benchmark::DoNotOptimize(released);
    hint = nalloc_extent_id_make(static_cast<std::uint16_t>(
        (extent.value + 1U) % NALLOC_LARGE_ZONE_GROUP_CAPACITY));
  }
}

void large_zone_independent_groups(benchmark::State &state) {
  const std::uint32_t fixture =
      1U + static_cast<std::uint32_t>(state.thread_index());
  nalloc_large_zone_group *const group = reset_group(fixture);
  if (group == nullptr) {
    state.SkipWithError("independent large-zone initialization failed");
    return;
  }
  auto hint = nalloc_extent_id_make(
      static_cast<std::uint16_t>(state.thread_index() * 31));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent = nalloc_extent_id_invalid();
    auto page = nalloc_page_id_invalid();
    bool claimed =
        nalloc_large_zone_group_try_claim(group, hint, &extent, &page);
    bool released =
        claimed && nalloc_large_zone_group_release_checked(group, page);
    benchmark::DoNotOptimize(released);
    hint = nalloc_extent_id_make(static_cast<std::uint16_t>(
        (extent.value + 1U) % NALLOC_LARGE_ZONE_GROUP_CAPACITY));
  }
}

nalloc_large_zone_group *shared_group() {
  static nalloc_large_zone_group *group = reset_group(16U);
  return group;
}

void large_zone_shared_group(benchmark::State &state) {
  nalloc_large_zone_group *const group = shared_group();
  if (group == nullptr) {
    state.SkipWithError("shared large-zone initialization failed");
    return;
  }
  auto hint = nalloc_extent_id_make(
      static_cast<std::uint16_t>(state.thread_index() * 31));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent = nalloc_extent_id_invalid();
    auto page = nalloc_page_id_invalid();
    bool claimed =
        nalloc_large_zone_group_try_claim(group, hint, &extent, &page);
    bool released =
        claimed && nalloc_large_zone_group_release_checked(group, page);
    benchmark::DoNotOptimize(released);
    hint = nalloc_extent_id_make(static_cast<std::uint16_t>(
        (extent.value + 1U) % NALLOC_LARGE_ZONE_GROUP_CAPACITY));
  }
}

void large_zone_shared_group_same_cursor(benchmark::State &state) {
  nalloc_large_zone_group *const group = shared_group();
  if (group == nullptr) {
    state.SkipWithError("shared large-zone initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent = nalloc_extent_id_invalid();
    auto page = nalloc_page_id_invalid();
    bool claimed = nalloc_large_zone_group_try_claim(
        group, nalloc_extent_id_make(0U), &extent, &page);
    bool released =
        claimed && nalloc_large_zone_group_release_checked(group, page);
    benchmark::DoNotOptimize(released);
  }
}

BENCHMARK(large_zone_map);
BENCHMARK(large_zone_claim_release);
BENCHMARK(large_zone_independent_groups)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(large_zone_shared_group)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(large_zone_shared_group_same_cursor)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);

} // namespace
