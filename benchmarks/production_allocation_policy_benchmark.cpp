#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/allocation_policy.h"

namespace {

constexpr std::size_t medium_256k = std::size_t{256U} * 1024U;
constexpr std::size_t medium_1m = std::size_t{1024U} * 1024U;

std::size_t next_request(std::uint32_t &state, std::size_t mask) {
  state = state * UINT32_C(1664525) + UINT32_C(1013904223);
  return (static_cast<std::size_t>(state) & mask) + 1U;
}

void allocation_policy_random_small(benchmark::State &state) {
  const auto *policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(
        random_state,
        static_cast<std::size_t>(NALLOC_SIZE_CLASS_SMALL_LIMIT - 1U));
    nalloc_allocation_route route =
        nalloc_allocation_policy_route(policy, request, 16U);
    benchmark::DoNotOptimize(route);
  }
}

void allocation_policy_random_alignment(benchmark::State &state) {
  const auto *policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(
        random_state,
        static_cast<std::size_t>(NALLOC_SIZE_CLASS_SMALL_LIMIT - 1U));
    const std::size_t alignment = std::size_t{1U} << static_cast<unsigned int>(
                                      (random_state >> 27U) % 13U);
    nalloc_allocation_route route =
        nalloc_allocation_policy_route(policy, request, alignment);
    benchmark::DoNotOptimize(route);
  }
}

void allocation_policy_fixed_small(benchmark::State &state) {
  const auto *policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_allocation_route route =
        nalloc_allocation_policy_route(policy, 64U, 16U);
    benchmark::DoNotOptimize(route);
  }
}

void allocation_policy_fixed_overaligned(benchmark::State &state) {
  const auto *policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_allocation_route route =
        nalloc_allocation_policy_route(policy, 33U, 64U);
    benchmark::DoNotOptimize(route);
  }
}

void allocation_policy_class_route(benchmark::State &state) {
  const nalloc_class_id size_class =
      nalloc_class_id_make(static_cast<std::uint8_t>(state.range(0)));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_allocation_route route =
        nalloc_allocation_policy_route_small(size_class);
    benchmark::DoNotOptimize(route);
  }
}

void allocation_policy_page_route(benchmark::State &state) {
  const auto *policy =
      nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
  const auto page_count = static_cast<std::uint32_t>(state.range(0));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_allocation_route route = nalloc_allocation_policy_route_pages(
        page_count, policy->medium_max_pages);
    benchmark::DoNotOptimize(route);
  }
}

void allocation_policy_mixed_regime(benchmark::State &state) {
  const auto *policy = nalloc_allocation_policy_record_for(
      static_cast<nalloc_allocation_policy_id>(state.range(0)));
  constexpr std::size_t requests[]{64U,       4097U,         32768U,
                                   32769U,    medium_256k,   medium_256k + 1U,
                                   medium_1m, medium_1m + 1U};
  std::size_t index = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_allocation_route route = nalloc_allocation_policy_route(
        policy, requests[index], index == 1U ? 4096U : 16U);
    benchmark::DoNotOptimize(route);
    index = (index + 1U) & 7U;
  }
}

BENCHMARK(allocation_policy_random_small);
BENCHMARK(allocation_policy_random_alignment);
BENCHMARK(allocation_policy_fixed_small);
BENCHMARK(allocation_policy_fixed_overaligned);
BENCHMARK(allocation_policy_class_route)->Arg(3);
BENCHMARK(allocation_policy_page_route)->Arg(256)->Arg(257);
BENCHMARK(allocation_policy_mixed_regime)
    ->Arg(NALLOC_ALLOCATION_POLICY_MEDIUM_256K)
    ->Arg(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);

} // namespace
