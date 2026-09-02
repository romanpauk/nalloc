#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/extent_class.h"
#include "test-support/extent_class_groups.h"

namespace {

nalloc_extent_class_group *reset_group(std::uint32_t fixture) {
  bool initialized = nalloc_test_extent_class_group_reset(
      fixture, nalloc_extent_class_id_make(8U),
      nalloc_chunk_id_make((fixture + 1U) * 1024U),
      NALLOC_EXTENT_CLASS_GROUP_CAPACITY);
  benchmark::DoNotOptimize(initialized);
  return initialized ? nalloc_test_extent_class_group(fixture) : nullptr;
}

void extent_class_map(benchmark::State &state) {
  constexpr std::size_t minimum = 256U * std::size_t{1024U};
  constexpr std::size_t maximum = NALLOC_EXTENT_MAX_BYTES;
  std::size_t size = minimum;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent_class = nalloc_extent_class_id_invalid();
    bool mapped = nalloc_extent_class_try_map(size, 4096U, &extent_class);
    benchmark::DoNotOptimize(mapped);
    benchmark::DoNotOptimize(extent_class.value);
    size += 4096U;
    if (size > maximum) {
      size = minimum;
    }
  }
}

void extent_class_claim_release(benchmark::State &state) {
  nalloc_extent_class_group *const group = reset_group(0U);
  if (group == nullptr) {
    state.SkipWithError("extent-class initialization failed");
    return;
  }
  auto hint = nalloc_extent_id_make(0U);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent = nalloc_extent_id_invalid();
    auto page = nalloc_page_id_invalid();
    bool claimed =
        nalloc_extent_class_group_try_claim(group, hint, &extent, &page);
    bool released =
        claimed && nalloc_extent_class_try_group_release(group, page);
    benchmark::DoNotOptimize(released);
    hint = nalloc_extent_id_make(static_cast<std::uint16_t>(
        (extent.value + 1U) % NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
  }
}

void extent_class_independent_groups(benchmark::State &state) {
  const std::uint32_t fixture =
      1U + static_cast<std::uint32_t>(state.thread_index());
  nalloc_extent_class_group *const group = reset_group(fixture);
  if (group == nullptr) {
    state.SkipWithError("independent extent-class initialization failed");
    return;
  }
  auto hint = nalloc_extent_id_make(
      static_cast<std::uint16_t>(state.thread_index() * 31));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent = nalloc_extent_id_invalid();
    auto page = nalloc_page_id_invalid();
    bool claimed =
        nalloc_extent_class_group_try_claim(group, hint, &extent, &page);
    bool released =
        claimed && nalloc_extent_class_try_group_release(group, page);
    benchmark::DoNotOptimize(released);
    hint = nalloc_extent_id_make(static_cast<std::uint16_t>(
        (extent.value + 1U) % NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
  }
}

nalloc_extent_class_group *shared_group() {
  static nalloc_extent_class_group *group = reset_group(16U);
  return group;
}

void extent_class_shared_group(benchmark::State &state) {
  nalloc_extent_class_group *const group = shared_group();
  if (group == nullptr) {
    state.SkipWithError("shared extent-class initialization failed");
    return;
  }
  auto hint = nalloc_extent_id_make(
      static_cast<std::uint16_t>(state.thread_index() * 31));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent = nalloc_extent_id_invalid();
    auto page = nalloc_page_id_invalid();
    bool claimed =
        nalloc_extent_class_group_try_claim(group, hint, &extent, &page);
    bool released =
        claimed && nalloc_extent_class_try_group_release(group, page);
    benchmark::DoNotOptimize(released);
    hint = nalloc_extent_id_make(static_cast<std::uint16_t>(
        (extent.value + 1U) % NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
  }
}

void extent_class_shared_group_same_cursor(benchmark::State &state) {
  nalloc_extent_class_group *const group = shared_group();
  if (group == nullptr) {
    state.SkipWithError("shared extent-class initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    auto extent = nalloc_extent_id_invalid();
    auto page = nalloc_page_id_invalid();
    bool claimed = nalloc_extent_class_group_try_claim(
        group, nalloc_extent_id_make(0U), &extent, &page);
    bool released =
        claimed && nalloc_extent_class_try_group_release(group, page);
    benchmark::DoNotOptimize(released);
  }
}

BENCHMARK(extent_class_map);
BENCHMARK(extent_class_claim_release);
BENCHMARK(extent_class_independent_groups)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(extent_class_shared_group)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(extent_class_shared_group_same_cursor)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);

} // namespace
