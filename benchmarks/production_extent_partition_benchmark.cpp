#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/extent_partition.h"

namespace {

void extent_partition_ordinary(benchmark::State &state) {
  const auto profile = static_cast<std::uint8_t>(state.range(0));
  const std::uint32_t limit =
      nalloc_extent_partition_records[profile].ordinary_chunk_count;
  std::uint32_t chunk = 0U;
  for (auto _ : state) {
    (void)_;
    bool ordinary = nalloc_extent_partition_try_chunk_is_ordinary(
        profile, nalloc_chunk_id_make(chunk));
    benchmark::DoNotOptimize(ordinary);
    chunk = chunk + 7919U < limit ? chunk + 7919U : 0U;
  }
}

void extent_partition_route(benchmark::State &state) {
  const auto profile = static_cast<std::uint8_t>(state.range(0));
  const auto &partition = nalloc_extent_partition_records[profile];
  const std::uint32_t reserved =
      partition.chunk_count - partition.ordinary_chunk_count;
  std::uint32_t offset = 0U;
  for (auto _ : state) {
    (void)_;
    nalloc_extent_partition_route route{};
    auto kind = nalloc_extent_partition_try_classify(
        profile, nalloc_chunk_id_make(partition.ordinary_chunk_count + offset),
        &route);
    benchmark::DoNotOptimize(kind);
    benchmark::DoNotOptimize(route);
    offset = offset + 7919U < reserved ? offset + 7919U : 0U;
  }
}

BENCHMARK(extent_partition_ordinary)->DenseRange(0, 2);
BENCHMARK(extent_partition_route)->DenseRange(0, 2);

} // namespace
