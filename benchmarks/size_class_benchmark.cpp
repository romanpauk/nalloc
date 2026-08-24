#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "experiments/size_classes/size_class_model.h"

namespace {

struct candidate_fixture {
  nalloc_size_class_candidate candidate{};
  std::array<std::uint8_t, NALLOC_SIZE_CLASS_MAP_ENTRIES> full_map{};
};

std::array<candidate_fixture, NALLOC_SIZE_CLASS_PROFILE_COUNT> candidates{};
bool candidates_ready = false;

void ensure_candidates() {
  if (candidates_ready) {
    return;
  }
  for (nalloc_size_class_profile profile = NALLOC_SIZE_CLASS_PROFILE_40;
       profile < NALLOC_SIZE_CLASS_PROFILE_COUNT; ++profile) {
    benchmark::DoNotOptimize(
        nalloc_size_class_generate(profile, &candidates[profile].candidate));
    nalloc_size_class_build_full_map(&candidates[profile].candidate,
                                     candidates[profile].full_map.data());
  }
  candidates_ready = true;
}

std::size_t next_request(std::uint32_t &state) {
  state = state * UINT32_C(1664525) + UINT32_C(1013904223);
  return static_cast<std::size_t>(state &
                                  (NALLOC_SIZE_CLASS_SMALL_LIMIT - 1U)) +
         1U;
}

void size_class_reference(benchmark::State &state) {
  ensure_candidates();
  const auto &candidate =
      candidates[static_cast<std::size_t>(state.range(0))].candidate;
  std::uint32_t random_state = 1;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(random_state);
    std::uint8_t class_id =
        nalloc_size_class_map_reference(&candidate, request);
    benchmark::DoNotOptimize(class_id);
  }
}

void size_class_compact(benchmark::State &state) {
  ensure_candidates();
  const auto &candidate =
      candidates[static_cast<std::size_t>(state.range(0))].candidate;
  std::uint32_t random_state = 1;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(random_state);
    std::uint8_t class_id = nalloc_size_class_map_compact(&candidate, request);
    benchmark::DoNotOptimize(class_id);
  }
}

void size_class_full_map(benchmark::State &state) {
  ensure_candidates();
  const auto &full_map =
      candidates[static_cast<std::size_t>(state.range(0))].full_map;
  std::uint32_t random_state = 1;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(random_state);
    std::uint8_t class_id =
        nalloc_size_class_map_full(full_map.data(), request);
    benchmark::DoNotOptimize(class_id);
  }
}

void size_class_40_arithmetic(benchmark::State &state) {
  std::uint32_t random_state = 1;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(random_state);
    std::uint8_t class_id = nalloc_size_class_map_40_arithmetic(request);
    benchmark::DoNotOptimize(class_id);
  }
}

BENCHMARK(size_class_reference)->DenseRange(0, 2);
BENCHMARK(size_class_compact)->DenseRange(0, 2);
BENCHMARK(size_class_full_map)->DenseRange(0, 2);
BENCHMARK(size_class_40_arithmetic);

} // namespace
