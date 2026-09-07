#include "heap_workload.h"
#include <benchmark/benchmark.h>

static void heap(benchmark::State &state, na_heap_pattern pattern) {
  auto batch = static_cast<uint32_t>(state.range(1));
  na_heap_work *work =
      na_heap_work_create(pattern, static_cast<size_t>(state.range(0)), batch,
                          static_cast<int>(state.range(2)));
  if (work == nullptr) {
    state.SkipWithError("heap fixture setup failed");
    return;
  }
  if (pattern == NA_HEAP_COLLECT) {
    na_heap_work_retain(work, static_cast<size_t>(state.range(3)));
  }
  while (state.KeepRunningBatch(batch)) {
    if (!na_heap_work_run(work)) {
      state.SkipWithError("heap workload failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.counters["roots"] = na_heap_work_roots(work);
  state.counters["retained_bytes"] =
      static_cast<double>(na_heap_work_cached(work));
  na_heap_work_destroy(work);
}

BENCHMARK_CAPTURE(heap, local, NA_HEAP_LOCAL)
    ->Args({16, 1, 0})
    ->Args({16, 64, 0})
    ->Args({2176, 16, 0})
    ->Args({65537, 16, 0})
    ->Args({2097152, 1, 0})
    ->Args({16, 64, 1})
    ->Args({2176, 16, 1})
    ->Args({65537, 16, 1});

static void api(benchmark::State &state, na_heap_operation operation) {
  auto batch = static_cast<uint32_t>(state.range(1));
  na_heap_work *work =
      na_heap_work_create(NA_HEAP_LOCAL, static_cast<size_t>(state.range(0)),
                          batch, static_cast<int>(state.range(3)));
  if (work == nullptr) {
    state.SkipWithError("heap fixture setup failed");
    return;
  }
  while (state.KeepRunningBatch(batch)) {
    if (!na_heap_work_api(work, operation,
                          static_cast<size_t>(state.range(2)))) {
      state.SkipWithError("heap API workload failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.counters["roots"] = na_heap_work_roots(work);
  na_heap_work_destroy(work);
}

BENCHMARK_CAPTURE(api, calloc, NA_HEAP_CALLOC)
    ->Args({16, 64, 0, 1})
    ->Args({2176, 16, 0, 1})
    ->Args({65537, 16, 0, 1})
    ->Args({2097152, 1, 0, 1});
BENCHMARK_CAPTURE(api, aligned, NA_HEAP_ALIGNED)
    ->Args({17, 64, 64, 0})
    ->Args({2177, 16, 4096, 0})
    ->Args({17, 64, 8192, 0})
    ->Args({17, 16, 4194304, 0});
BENCHMARK_CAPTURE(api, realloc, NA_HEAP_REALLOC)
    ->Args({17, 64, 31, 1})
    ->Args({17, 64, 33, 1})
    ->Args({2177, 16, 2304, 1})
    ->Args({2177, 16, 2305, 1})
    ->Args({65537, 16, 69632, 1})
    ->Args({65537, 16, 69633, 1});
BENCHMARK_CAPTURE(heap, refill, NA_HEAP_LOCAL)
    ->Args({2048, 64, 0})
    ->Args({2048, 512, 0})
    ->Args({2048, 4096, 0});
BENCHMARK_CAPTURE(heap, mixed, NA_HEAP_MIXED)
    ->Args({0, 112, 0})
    ->Args({0, 112, 1});
BENCHMARK_CAPTURE(heap, phase, NA_HEAP_PHASE)
    ->Args({0, 64, 0})
    ->Args({0, 64, 1});
BENCHMARK_CAPTURE(heap, detach, NA_HEAP_DETACH)
    ->Args({16, 1, 0})
    ->Args({2176, 16, 0});
BENCHMARK_CAPTURE(heap, remote, NA_HEAP_REMOTE)
    ->Args({16, 64, 0})
    ->Args({2176, 16, 0})
    ->Args({16, 64, 1})
    ->Args({2176, 16, 1})
    ->MeasureProcessCPUTime()
    ->UseRealTime();

BENCHMARK_CAPTURE(heap, retention, NA_HEAP_COLLECT)
    ->Args({2048, 1024, 1, 0})
    ->Args({2048, 1024, 1, 65536})
    ->Args({2048, 1024, 1, 524288})
    ->Args({2048, 1024, 1, 1048576})
    ->Args({2048, 1024, 1, 2097152})
    ->Args({2097152, 1, 1, 0})
    ->Args({2097152, 1, 1, 65536})
    ->Args({2097152, 1, 1, 524288})
    ->Args({2097152, 1, 1, 1048576})
    ->Args({2097152, 1, 1, 2097152});
