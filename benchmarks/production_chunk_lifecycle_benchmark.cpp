#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/chunk_lifecycle.h"
#include "test-support/chunk_lifecycle_records.h"

namespace {

nalloc_chunk_lifecycle_record *reset_lifecycle(std::uint32_t index) {
  bool initialized = nalloc_test_chunk_lifecycle_record_reset(index);
  benchmark::DoNotOptimize(initialized);
  return initialized ? nalloc_test_chunk_lifecycle_record(index) : nullptr;
}

void chunk_lifecycle_begin_abort(benchmark::State &state) {
  nalloc_chunk_lifecycle_record *const record = reset_lifecycle(0U);
  if (record == nullptr) {
    state.SkipWithError("chunk lifecycle initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_owner_stamp stamp{};
    bool succeeded = nalloc_chunk_lifecycle_begin_claimed(
                         record, nalloc_owner_token_make(1U), &stamp) ==
                         NALLOC_CHUNK_LIFECYCLE_OK &&
                     nalloc_chunk_lifecycle_abort_initialization(
                         record, stamp) == NALLOC_CHUNK_LIFECYCLE_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void chunk_lifecycle_full_ownership_cycle(benchmark::State &state) {
  nalloc_chunk_lifecycle_record *const record = reset_lifecycle(1U);
  if (record == nullptr) {
    state.SkipWithError("chunk lifecycle initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_owner_stamp stamp{};
    bool succeeded = nalloc_chunk_lifecycle_begin_claimed(
                         record, nalloc_owner_token_make(2U), &stamp) ==
                         NALLOC_CHUNK_LIFECYCLE_OK &&
                     nalloc_chunk_lifecycle_publish_initialized(
                         record, stamp) == NALLOC_CHUNK_LIFECYCLE_OK &&
                     nalloc_chunk_lifecycle_begin_retire(record, stamp) ==
                         NALLOC_CHUNK_LIFECYCLE_OK &&
                     nalloc_chunk_lifecycle_finish_retire(record, stamp) ==
                         NALLOC_CHUNK_LIFECYCLE_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void chunk_lifecycle_adopt_restore(benchmark::State &state) {
  nalloc_chunk_lifecycle_record *const record = reset_lifecycle(2U);
  if (record == nullptr) {
    state.SkipWithError("chunk lifecycle initialization failed");
    return;
  }
  nalloc_chunk_owner_stamp abandoned{};
  if (nalloc_chunk_lifecycle_begin_claimed(record, nalloc_owner_token_make(3U),
                                           &abandoned) !=
          NALLOC_CHUNK_LIFECYCLE_OK ||
      nalloc_chunk_lifecycle_publish_initialized(record, abandoned) !=
          NALLOC_CHUNK_LIFECYCLE_OK ||
      nalloc_chunk_lifecycle_publish_abandoned(record, abandoned) !=
          NALLOC_CHUNK_LIFECYCLE_OK) {
    state.SkipWithError("chunk abandonment setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_owner_stamp adopting{};
    nalloc_chunk_owner_stamp restored{};
    bool succeeded = nalloc_chunk_lifecycle_begin_adoption(
                         record, abandoned, nalloc_owner_token_make(4U),
                         &adopting) == NALLOC_CHUNK_LIFECYCLE_OK &&
                     nalloc_chunk_lifecycle_restore_abandoned(
                         record, adopting, abandoned.owner, &restored) ==
                         NALLOC_CHUNK_LIFECYCLE_OK;
    benchmark::DoNotOptimize(succeeded);
    if (succeeded) {
      abandoned = restored;
    }
  }
}

void chunk_lifecycle_snapshot(benchmark::State &state) {
  nalloc_chunk_lifecycle_record *const record = reset_lifecycle(3U);
  if (record == nullptr) {
    state.SkipWithError("chunk lifecycle initialization failed");
    return;
  }
  nalloc_chunk_owner_stamp stamp{};
  if (nalloc_chunk_lifecycle_begin_claimed(record, nalloc_owner_token_make(5U),
                                           &stamp) !=
          NALLOC_CHUNK_LIFECYCLE_OK ||
      nalloc_chunk_lifecycle_publish_initialized(record, stamp) !=
          NALLOC_CHUNK_LIFECYCLE_OK) {
    state.SkipWithError("chunk ownership setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_lifecycle_snapshot snapshot{};
    bool read = nalloc_chunk_lifecycle_snapshot_read(record, &snapshot);
    benchmark::DoNotOptimize(read);
    benchmark::DoNotOptimize(snapshot.raw);
  }
}

void chunk_lifecycle_independent_records(benchmark::State &state,
                                         bool cache_line_spaced) {
  const std::uint32_t thread = static_cast<std::uint32_t>(state.thread_index());
  const std::uint32_t index =
      UINT32_C(64) + (cache_line_spaced ? thread * UINT32_C(8) : thread);
  nalloc_chunk_lifecycle_record *const record = reset_lifecycle(index);
  if (record == nullptr) {
    state.SkipWithError("chunk lifecycle initialization failed");
    return;
  }
  const nalloc_owner_token owner = nalloc_owner_token_make(thread + 10U);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_owner_stamp stamp{};
    bool succeeded =
        nalloc_chunk_lifecycle_begin_claimed(record, owner, &stamp) ==
            NALLOC_CHUNK_LIFECYCLE_OK &&
        nalloc_chunk_lifecycle_abort_initialization(record, stamp) ==
            NALLOC_CHUNK_LIFECYCLE_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void chunk_lifecycle_dense_records(benchmark::State &state) {
  chunk_lifecycle_independent_records(state, false);
}

void chunk_lifecycle_spaced_records(benchmark::State &state) {
  chunk_lifecycle_independent_records(state, true);
}

BENCHMARK(chunk_lifecycle_begin_abort);
BENCHMARK(chunk_lifecycle_full_ownership_cycle);
BENCHMARK(chunk_lifecycle_adopt_restore);
BENCHMARK(chunk_lifecycle_snapshot);
BENCHMARK(chunk_lifecycle_dense_records)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(chunk_lifecycle_spaced_records)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);

} // namespace
