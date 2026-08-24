#include <cstdint>

#include <benchmark/benchmark.h>

static void framework_smoke(benchmark::State &state) {
  std::uint64_t value = 0;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    benchmark::DoNotOptimize(value);
    ++value;
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK(framework_smoke);
