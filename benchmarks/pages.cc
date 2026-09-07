#include "pages_workload.h"

#include <benchmark/benchmark.h>

static void pages(benchmark::State &state, int touch) {
  // Google Benchmark synchronizes all threads at loop entry and exit.
  static na_page_work *work;
  auto batch = static_cast<uint32_t>(state.range(1));
  if (state.thread_index() == 0) {
    work = na_page_work_create(static_cast<uint32_t>(state.range(0)), batch,
                               static_cast<unsigned>(state.threads()), touch);
  }
  while (state.KeepRunningBatch(batch)) {
    if (work == nullptr ||
        !na_page_work_run(work, static_cast<unsigned>(state.thread_index()))) {
      state.SkipWithError("page workload failed");
      // The next loop check joins the exit barrier before fixture teardown.
    }
  }
  state.SetItemsProcessed(state.iterations());
  if (state.thread_index() == 0 && work != nullptr) {
    state.counters["roots"] = na_page_work_roots(work);
    na_page_work_destroy(work);
  }
}

BENCHMARK_CAPTURE(pages, retained, 0)
    ->Args({1, 1})
    ->Args({1, 32})
    ->Args({16, 16})
    ->Args({65, 8})
    ->UseRealTime()
    ->Threads(1)
    ->Threads(4);
BENCHMARK_CAPTURE(pages, touched, 1)
    ->Args({1, 32})
    ->Args({16, 16})
    ->Args({65, 8})
    ->UseRealTime()
    ->Threads(1)
    ->Threads(4);
