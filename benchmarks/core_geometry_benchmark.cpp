#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry.h"

namespace {

nalloc_geometry geometry{};
bool geometry_ready = false;

void ensure_geometry() {
  if (geometry_ready) {
    return;
  }
  const nalloc_geometry_config config{
      NALLOC_GEOMETRY_G4,
      4096U,
      std::uintptr_t{1} << 40U,
      std::uintptr_t{32} << 40U,
  };
  benchmark::DoNotOptimize(nalloc_geometry_configure(config, &geometry));
  geometry_ready = true;
}

void core_descriptor_from_page(benchmark::State &state) {
  ensure_geometry();
  std::uint32_t value = 0U;
  constexpr std::uint32_t page_mask = (UINT32_C(1) << 30U) - 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const nalloc_page_id page_id = nalloc_page_id_make(value);
    std::uintptr_t descriptor =
        nalloc_geometry_descriptor_unchecked(&geometry, page_id);
    benchmark::DoNotOptimize(descriptor);
    value = (value + 1U) & page_mask;
  }
}

void core_descriptor_from_address_checked(benchmark::State &state) {
  ensure_geometry();
  std::uint32_t value = 0U;
  constexpr std::uint32_t page_mask = (UINT32_C(1) << 30U) - 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::uintptr_t address =
        geometry.user_base + (static_cast<std::uintptr_t>(value) << 12U);
    std::uintptr_t descriptor = 0U;
    bool valid = nalloc_geometry_descriptor_for_address_checked(
        &geometry, address, &descriptor);
    benchmark::DoNotOptimize(valid);
    benchmark::DoNotOptimize(descriptor);
    value = (value + 1U) & page_mask;
  }
}

void core_shadow_dependency_chain(benchmark::State &state) {
  ensure_geometry();
  std::uintptr_t address = geometry.user_base;
  constexpr std::uintptr_t page_mask =
      (std::uintptr_t{1} << 30U) - std::uintptr_t{1};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t descriptor =
        nalloc_shadow_for_address_unchecked(&geometry.descriptors, address);
    benchmark::DoNotOptimize(descriptor);
    const std::uintptr_t next_page =
        ((descriptor - geometry.descriptor_base) / NALLOC_DESCRIPTOR_BYTES +
         1U) &
        page_mask;
    address = geometry.user_base + (next_page << geometry.page_shift);
  }
  benchmark::DoNotOptimize(address);
}

void core_page_id_to_address(benchmark::State &state) {
  ensure_geometry();
  std::uint32_t value = 0U;
  constexpr std::uint32_t page_mask = (UINT32_C(1) << 30U) - 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = nalloc_geometry_page_address_unchecked(
        &geometry, nalloc_page_id_make(value));
    benchmark::DoNotOptimize(address);
    value = (value + 1U) & page_mask;
  }
}

BENCHMARK(core_descriptor_from_page);
BENCHMARK(core_descriptor_from_address_checked);
BENCHMARK(core_shadow_dependency_chain);
BENCHMARK(core_page_id_to_address);

} // namespace
