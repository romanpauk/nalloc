#include "workload.h"

#include <benchmark/benchmark.h>

static void run(benchmark::State &state, na_pattern pattern) {
  auto capacity = static_cast<uint32_t>(state.range(0));
  auto count = static_cast<uint32_t>(state.range(1));
  auto batch = static_cast<uint32_t>(state.range(2));
  auto alignment = static_cast<uint32_t>(state.range(3));
  na_workload *work =
      na_workload_create(pattern, capacity, count, batch, alignment);
  if (work == nullptr) {
    state.SkipWithError("workload setup failed");
    return;
  }
  // Each reported iteration is a take/give pair, or a failed take for NA_MISS.
  while (state.KeepRunningBatch(batch)) {
    if (!na_workload_run(work)) {
      state.SkipWithError("workload violated its expected allocation pattern");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.counters["metadata_bytes"] = na_workload_metadata(work);
  na_workload_destroy(work);
}

BENCHMARK_CAPTURE(run, fixed, NA_LOCAL)
    ->Args({64, 1, 1, 1})
    ->Args({256, 1, 64, 1})
    ->Args({4096, 1, 4096, 1})
    ->Args({256, 1, 32, 8});
BENCHMARK_CAPTURE(run, sparse, NA_SPARSE)->Args({4096, 1, 64, 1});
BENCHMARK_CAPTURE(run, variable, NA_LOCAL)
    ->Args({512, 17, 16, 1})
    ->Args({4096, 65, 32, 1})
    ->Args({512, 17, 16, 16});
BENCHMARK_CAPTURE(run, mixed, NA_MIXED)->Args({512, 8, 32, 1});
BENCHMARK_CAPTURE(run, fragmented_miss, NA_MISS)->Args({512, 17, 64, 1});
BENCHMARK_CAPTURE(run, remote, NA_REMOTE)
    ->Args({256, 1, 64, 1})
    ->Args({512, 17, 16, 1})
    ->MeasureProcessCPUTime()
    ->UseRealTime();
