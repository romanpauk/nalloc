#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/run_head.h"
#include "test-support/run_head_records.h"

namespace {

nalloc_run_head_record *reset_run_head(std::uint32_t index) {
  bool initialized = nalloc_test_run_head_record_reset(index);
  benchmark::DoNotOptimize(initialized);
  return initialized ? nalloc_test_run_head_record(index) : nullptr;
}

nalloc_run_head_fields benchmark_fields() {
  return {32768U, 8U, 0U, 0U, 12U, NALLOC_RUN_HEAD_FLAG_COMMITTED};
}

void run_head_local_lifetime(benchmark::State &state) {
  nalloc_run_head_record *const record = reset_run_head(0U);
  if (record == nullptr) {
    state.SkipWithError("run-head setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_run_head_stamp stamp{};
    bool succeeded =
        nalloc_run_head_activate(record, nalloc_owner_token_make(1U),
                                 benchmark_fields(),
                                 &stamp) == NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_begin_retire(record, stamp, NALLOC_RUN_HEAD_LIVE) ==
            NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_finish_retire(record, stamp) == NALLOC_RUN_HEAD_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void run_head_remote_lifetime(benchmark::State &state) {
  nalloc_run_head_record *const record = reset_run_head(1U);
  if (record == nullptr) {
    state.SkipWithError("run-head setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_run_head_stamp stamp{};
    bool succeeded =
        nalloc_run_head_activate(record, nalloc_owner_token_make(2U),
                                 benchmark_fields(),
                                 &stamp) == NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_begin_return(record, stamp) == NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_publish_returned(
            record, stamp, nalloc_page_id_invalid()) == NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_begin_retire(record, stamp, NALLOC_RUN_HEAD_RETURNED) ==
            NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_finish_retire(record, stamp) == NALLOC_RUN_HEAD_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void run_head_live_snapshot(benchmark::State &state) {
  nalloc_run_head_record *const record = reset_run_head(2U);
  nalloc_run_head_stamp stamp{};
  if (record == nullptr ||
      nalloc_run_head_activate(record, nalloc_owner_token_make(3U),
                               benchmark_fields(),
                               &stamp) != NALLOC_RUN_HEAD_OK) {
    state.SkipWithError("run-head setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_run_head_snapshot snapshot{};
    bool read = nalloc_run_head_snapshot_read(record, &snapshot);
    benchmark::DoNotOptimize(read);
    benchmark::DoNotOptimize(snapshot.raw);
  }
}

void run_head_independent_records(benchmark::State &state,
                                  bool cache_line_spaced) {
  const auto thread = static_cast<std::uint32_t>(state.thread_index());
  const std::uint32_t index =
      UINT32_C(64) + (cache_line_spaced ? thread * UINT32_C(2) : thread);
  nalloc_run_head_record *const record = reset_run_head(index);
  if (record == nullptr) {
    state.SkipWithError("run-head setup failed");
    return;
  }
  const nalloc_owner_token owner = nalloc_owner_token_make(thread + 10U);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_run_head_stamp stamp{};
    bool succeeded =
        nalloc_run_head_activate(record, owner, benchmark_fields(), &stamp) ==
            NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_begin_retire(record, stamp, NALLOC_RUN_HEAD_LIVE) ==
            NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_finish_retire(record, stamp) == NALLOC_RUN_HEAD_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void run_head_dense_records(benchmark::State &state) {
  run_head_independent_records(state, false);
}

void run_head_spaced_records(benchmark::State &state) {
  run_head_independent_records(state, true);
}

BENCHMARK(run_head_local_lifetime);
BENCHMARK(run_head_remote_lifetime);
BENCHMARK(run_head_live_snapshot);
BENCHMARK(run_head_dense_records)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(run_head_spaced_records)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);

} // namespace
