#include <array>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "experiments/reciprocals/reciprocal_model.h"

namespace {

constexpr std::uint32_t kSlabBytes = NALLOC_RECIPROCAL_MAX_SLAB_BYTES;

std::uint32_t next_offset(std::uint32_t &state) {
  state = state * UINT32_C(1664525) + UINT32_C(1013904223);
  return state & (kSlabBytes - 1U);
}

void runtime_division(benchmark::State &state) {
  const auto divisor = static_cast<std::uint32_t>(state.range(0));
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_reciprocal_result result =
        nalloc_runtime_divide(divisor, next_offset(random_state));
    benchmark::DoNotOptimize(result);
  }
}

void reciprocal_division(benchmark::State &state) {
  const auto divisor = static_cast<std::uint32_t>(state.range(0));
  nalloc_reciprocal_u32 reciprocal{};
  benchmark::DoNotOptimize(nalloc_reciprocal_generate(divisor, &reciprocal));
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_reciprocal_result result =
        nalloc_reciprocal_divide(reciprocal, next_offset(random_state));
    benchmark::DoNotOptimize(result);
  }
}

void bounded_reciprocal_quotient(benchmark::State &state) {
  const auto divisor = static_cast<std::uint32_t>(state.range(0));
  nalloc_reciprocal_u32 reciprocal{};
  benchmark::DoNotOptimize(nalloc_reciprocal_generate(divisor, &reciprocal));
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uint32_t quotient = nalloc_reciprocal_quotient_bounded(
        reciprocal, next_offset(random_state));
    benchmark::DoNotOptimize(quotient);
  }
}

void checked_exact_slot(benchmark::State &state) {
  const auto divisor = static_cast<std::uint32_t>(state.range(0));
  nalloc_reciprocal_u32 reciprocal{};
  benchmark::DoNotOptimize(nalloc_reciprocal_generate(divisor, &reciprocal));
  constexpr std::uintptr_t slab_base = std::uintptr_t{0x10000000};
  const std::uint16_t slot_count = static_cast<std::uint16_t>(
      kSlabBytes / divisor < 256U ? kSlabBytes / divisor : 256U);
  std::uint16_t input_slot = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uint16_t output_slot = 0U;
    const std::uintptr_t address =
        slab_base + static_cast<std::uintptr_t>(input_slot) * divisor;
    bool valid = nalloc_slot_from_address_checked(
        reciprocal, slab_base, address, kSlabBytes, slot_count, &output_slot);
    benchmark::DoNotOptimize(valid);
    benchmark::DoNotOptimize(output_slot);
    input_slot = static_cast<std::uint16_t>((input_slot + 1U) % slot_count);
  }
}

void checked_mixed_address(benchmark::State &state) {
  const auto divisor = static_cast<std::uint32_t>(state.range(0));
  nalloc_reciprocal_u32 reciprocal{};
  benchmark::DoNotOptimize(nalloc_reciprocal_generate(divisor, &reciprocal));
  constexpr std::uintptr_t slab_base = std::uintptr_t{0x10000000};
  const std::uint16_t slot_count = static_cast<std::uint16_t>(
      kSlabBytes / divisor < 256U ? kSlabBytes / divisor : 256U);
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uint16_t output_slot = 0U;
    const std::uintptr_t address = slab_base + next_offset(random_state);
    bool valid = nalloc_slot_from_address_checked(
        reciprocal, slab_base, address, kSlabBytes, slot_count, &output_slot);
    benchmark::DoNotOptimize(valid);
    benchmark::DoNotOptimize(output_slot);
  }
}

template <std::uint32_t Divisor>
void constant_division(benchmark::State &state) {
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::uint32_t numerator = next_offset(random_state);
    std::array<std::uint32_t, 2> result{
        numerator / Divisor,
        numerator % Divisor,
    };
    benchmark::DoNotOptimize(result);
  }
}

const auto representative_divisors = benchmark::CreateRange(16, 32768, 4);

BENCHMARK(runtime_division)->ArgsProduct({representative_divisors});
BENCHMARK(reciprocal_division)->ArgsProduct({representative_divisors});
BENCHMARK(bounded_reciprocal_quotient)->ArgsProduct({representative_divisors});
BENCHMARK(checked_exact_slot)->ArgsProduct({representative_divisors});
BENCHMARK(checked_mixed_address)->ArgsProduct({representative_divisors});
BENCHMARK_TEMPLATE(constant_division, 16U);
BENCHMARK_TEMPLATE(constant_division, 48U);
BENCHMARK_TEMPLATE(constant_division, 80U);
BENCHMARK_TEMPLATE(constant_division, 192U);
BENCHMARK_TEMPLATE(constant_division, 320U);
BENCHMARK_TEMPLATE(constant_division, 768U);
BENCHMARK_TEMPLATE(constant_division, 4096U);
BENCHMARK_TEMPLATE(constant_division, 32768U);

} // namespace
