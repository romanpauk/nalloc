#include "block_workload.h"

#include <benchmark/benchmark.h>

static void block(benchmark::State &state, na_block_pattern pattern) {
  auto batch = static_cast<uint32_t>(state.range(3));
  na_block_work *work =
      na_block_work_create(pattern, static_cast<uint32_t>(state.range(0)),
                           static_cast<uint32_t>(state.range(1)),
                           static_cast<uint32_t>(state.range(2)), batch);
  if (work == nullptr) {
    state.SkipWithError("block fixture setup failed");
    return;
  }
  while (state.KeepRunningBatch(batch)) {
    if (!na_block_work_run(work)) {
      state.SkipWithError("block workload failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.counters["max_chain"] = na_block_work_chain(work);
  na_block_work_destroy(work);
}

BENCHMARK_CAPTURE(block, local, NA_BLOCK_LOCAL)
    ->Args({1, 16, 1, 1})
    ->Args({1, 16, 1, 64})
    ->Args({16, 128, 17, 16});
BENCHMARK_CAPTURE(block, cycle, NA_BLOCK_CYCLE)
    ->Args({1, 16, 1, 1})
    ->Args({16, 128, 17, 1});
BENCHMARK_CAPTURE(block, remote, NA_BLOCK_REMOTE)
    ->Args({1, 16, 1, 64})
    ->Args({16, 128, 17, 16})
    ->MeasureProcessCPUTime()
    ->UseRealTime();
BENCHMARK_CAPTURE(block, lookup, NA_BLOCK_LOOKUP)
    ->Args({1, 16, 1, 1})
    ->Args({1, 16, 1, 64})
    ->Args({1, 16, 1, 512})
    ->Args({1, 16, 1, 1024});
BENCHMARK_CAPTURE(block, adopt, NA_BLOCK_ADOPT)
    ->Args({1, 16, 1, 1})
    ->Args({16, 128, 17, 1});
BENCHMARK_CAPTURE(block, handoff, NA_BLOCK_HANDOFF)
    ->Args({1, 16, 1, 1})
    ->Args({1, 16, 1, 16})
    ->Args({16, 128, 17, 16})
    ->MeasureProcessCPUTime()
    ->UseRealTime();
