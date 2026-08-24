#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/metadata_commit.h"
#include "test-support/metadata_commit_records.h"

namespace {

nalloc_metadata_commit_record *reset_commit(std::uint32_t index) {
  bool initialized = nalloc_test_metadata_commit_record_reset(index);
  benchmark::DoNotOptimize(initialized);
  return initialized ? nalloc_test_metadata_commit_record(index) : nullptr;
}

void metadata_commit_begin_abort(benchmark::State &state) {
  nalloc_metadata_commit_record *const record = reset_commit(0U);
  if (record == nullptr) {
    state.SkipWithError("metadata commit initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_metadata_commit_stamp stamp{};
    bool succeeded = nalloc_metadata_commit_try_begin(
                         record, nalloc_owner_token_make(1U), &stamp) ==
                         NALLOC_METADATA_COMMIT_ACQUIRED &&
                     nalloc_metadata_commit_abort_unstarted(record, stamp) ==
                         NALLOC_METADATA_COMMIT_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void metadata_commit_rollback(benchmark::State &state) {
  nalloc_metadata_commit_record *const record = reset_commit(1U);
  if (record == nullptr) {
    state.SkipWithError("metadata commit initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_metadata_commit_stamp stamp{};
    bool succeeded = nalloc_metadata_commit_try_begin(
                         record, nalloc_owner_token_make(2U), &stamp) ==
                         NALLOC_METADATA_COMMIT_ACQUIRED &&
                     nalloc_metadata_commit_begin_rollback(record, stamp) ==
                         NALLOC_METADATA_COMMIT_OK &&
                     nalloc_metadata_commit_finish_rollback(record, stamp) ==
                         NALLOC_METADATA_COMMIT_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void metadata_commit_observe(benchmark::State &state, bool ready) {
  const std::uint32_t index = ready ? 2U : 3U;
  nalloc_metadata_commit_record *const record = reset_commit(index);
  if (record == nullptr) {
    state.SkipWithError("metadata commit initialization failed");
    return;
  }
  nalloc_metadata_commit_stamp owner{};
  if (nalloc_metadata_commit_try_begin(record, nalloc_owner_token_make(3U),
                                       &owner) !=
      NALLOC_METADATA_COMMIT_ACQUIRED) {
    state.SkipWithError("metadata commit setup failed");
    return;
  }
  if (ready && nalloc_metadata_commit_publish(record, owner) !=
                   NALLOC_METADATA_COMMIT_OK) {
    state.SkipWithError("metadata publication setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_metadata_commit_stamp ignored{};
    nalloc_metadata_commit_try_result result = nalloc_metadata_commit_try_begin(
        record, nalloc_owner_token_make(4U), &ignored);
    benchmark::DoNotOptimize(result);
  }
}

void metadata_commit_ready(benchmark::State &state) {
  metadata_commit_observe(state, true);
}

void metadata_commit_skip(benchmark::State &state) {
  metadata_commit_observe(state, false);
}

void metadata_commit_independent_records(benchmark::State &state,
                                         bool cache_line_spaced) {
  const std::uint32_t thread = static_cast<std::uint32_t>(state.thread_index());
  const std::uint32_t index =
      UINT32_C(64) + (cache_line_spaced ? thread * UINT32_C(8) : thread);
  nalloc_metadata_commit_record *const record = reset_commit(index);
  if (record == nullptr) {
    state.SkipWithError("metadata commit initialization failed");
    return;
  }
  const nalloc_owner_token owner = nalloc_owner_token_make(thread + 10U);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_metadata_commit_stamp stamp{};
    bool succeeded = nalloc_metadata_commit_try_begin(record, owner, &stamp) ==
                         NALLOC_METADATA_COMMIT_ACQUIRED &&
                     nalloc_metadata_commit_abort_unstarted(record, stamp) ==
                         NALLOC_METADATA_COMMIT_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void metadata_commit_dense_records(benchmark::State &state) {
  metadata_commit_independent_records(state, false);
}

void metadata_commit_spaced_records(benchmark::State &state) {
  metadata_commit_independent_records(state, true);
}

BENCHMARK(metadata_commit_begin_abort);
BENCHMARK(metadata_commit_rollback);
BENCHMARK(metadata_commit_ready);
BENCHMARK(metadata_commit_skip);
BENCHMARK(metadata_commit_dense_records)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(metadata_commit_spaced_records)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);

} // namespace
