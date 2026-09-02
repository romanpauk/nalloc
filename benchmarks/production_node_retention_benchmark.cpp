#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/node_retention.h"

namespace {

constexpr nalloc_retention_policy pass_policy{0U, 4096U, 16U, 8U, 0U};

void node_retention_plan(benchmark::State &state, bool mixed,
                         bool include_shared) {
  const auto owner_count = static_cast<std::uint16_t>(state.range(0));
  std::array<nalloc_owner_retention, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      owners{};
  std::array<nalloc_retention_policy, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      policies{};
  std::uint64_t retained_pages = 0U;
  for (std::uint16_t index = 0U; index < owner_count; ++index) {
    const auto retained = static_cast<std::uint16_t>(
        256U + (static_cast<unsigned int>(index) % 16U) * 128U);
    const auto protected_pages = static_cast<std::uint16_t>(
        mixed ? static_cast<unsigned int>(retained / 8U) : 0U);
    const std::uint8_t eligible =
        static_cast<std::uint8_t>(mixed && index % 7U == 0U ? 0U : 1U);
    owners[index] = {retained, protected_pages, eligible, {0U, 0U, 0U}};
    retained_pages += retained;
  }
  const std::uint32_t shared_retained_pages =
      include_shared ? NALLOC_EXTENT_RETENTION_PAGE_CAPACITY : 0U;
  const nalloc_shared_retention shared{
      shared_retained_pages,
      mixed ? shared_retained_pages / 8U : 0U,
      UINT8_C(1),
      {0U, 0U, 0U},
  };
  retained_pages += shared_retained_pages;
  const std::uint64_t node_limit = retained_pages * UINT64_C(3) / UINT64_C(4);
  std::uint32_t shared_page_limit = 0U;
  std::uint64_t shortfall = 0U;
  for (auto _ : state) {
    const bool planned = nalloc_node_retention_plan(
        owners.data(), owner_count, &shared, node_limit, &pass_policy,
        policies.data(), &shared_page_limit, &shortfall);
    if (!planned) {
      state.SkipWithError("node retention plan failed");
      break;
    }
    benchmark::DoNotOptimize(policies.data());
    benchmark::DoNotOptimize(shared_page_limit);
    benchmark::DoNotOptimize(shortfall);
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * owner_count);
  state.counters["owners"] = static_cast<double>(owner_count);
}

void node_retention_all_eligible(benchmark::State &state) {
  node_retention_plan(state, false, false);
}

void node_retention_mixed(benchmark::State &state) {
  node_retention_plan(state, true, false);
}

void node_retention_with_shared(benchmark::State &state) {
  node_retention_plan(state, true, true);
}

BENCHMARK(node_retention_all_eligible)->Arg(1)->Arg(64)->Arg(1024)->Arg(4095);
BENCHMARK(node_retention_mixed)->Arg(1)->Arg(64)->Arg(1024)->Arg(4095);
BENCHMARK(node_retention_with_shared)->Arg(1)->Arg(64)->Arg(1024)->Arg(4095);

} // namespace
