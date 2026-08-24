#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "experiments/geometry/geometry_arithmetic.h"

namespace {

constexpr nalloc_geometry_model geometry{std::uintptr_t{1} << 44U,
                                         std::uintptr_t{1} << 36U,
                                         std::uintptr_t{1} << 42U, 12};

static void shadow_lookup_unchecked(benchmark::State &state) {
  std::uintptr_t offset = 0;
  constexpr std::uintptr_t mask = geometry.window_bytes - 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::uintptr_t address = geometry.user_base + offset;
    std::uintptr_t descriptor =
        nalloc_geometry_descriptor_unchecked(&geometry, address);
    benchmark::DoNotOptimize(descriptor);
    offset = (offset + 4096U) & mask;
  }
}

static void shadow_lookup_checked(benchmark::State &state) {
  std::uintptr_t offset = 0;
  constexpr std::uintptr_t mask = geometry.window_bytes - 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t descriptor = 0;
    const std::uintptr_t address = geometry.user_base + offset;
    bool valid =
        nalloc_geometry_descriptor_checked(&geometry, address, &descriptor);
    benchmark::DoNotOptimize(valid);
    benchmark::DoNotOptimize(descriptor);
    offset = (offset + 4096U) & mask;
  }
}

static void shadow_lookup_independent(benchmark::State &state) {
  std::array<std::uintptr_t, 64> addresses{};
  for (std::size_t index = 0; index < addresses.size(); ++index) {
    addresses[index] = geometry.user_base + index * 4096U;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    for (const std::uintptr_t address : addresses) {
      std::uintptr_t descriptor =
          nalloc_geometry_descriptor_unchecked(&geometry, address);
      benchmark::DoNotOptimize(descriptor);
    }
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(addresses.size()));
}

static void page_id_to_address(benchmark::State &state) {
  std::uint32_t page_id = 0;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0;
    bool valid =
        nalloc_geometry_page_address_checked(&geometry, page_id, &address);
    benchmark::DoNotOptimize(valid);
    benchmark::DoNotOptimize(address);
    page_id = (page_id + 1U) & ((1U << 30U) - 1U);
  }
}

BENCHMARK(shadow_lookup_unchecked);
BENCHMARK(shadow_lookup_checked);
BENCHMARK(shadow_lookup_independent);
BENCHMARK(page_id_to_address);

} // namespace
