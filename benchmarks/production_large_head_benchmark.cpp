#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/large_head.h"
#include "test-support/large_head_records.h"

namespace {

nalloc_large_head_record *reset_large_head(std::uint32_t index) {
  bool initialized = nalloc_test_large_head_record_reset(index);
  benchmark::DoNotOptimize(initialized);
  return initialized ? nalloc_test_large_head_record(index) : nullptr;
}

nalloc_large_head_fields benchmark_fields() {
  return {UINT32_C(262144),
          UINT32_C(64),
          0U,
          16U,
          nalloc_large_zone_id_make(0U),
          NALLOC_LARGE_HEAD_FLAG_COMMITTED,
          {0U, 0U, 0U}};
}

void large_head_lifetime(benchmark::State &state, bool retain) {
  nalloc_large_head_record *const record =
      reset_large_head(retain ? UINT32_C(1) : UINT32_C(0));
  if (record == nullptr) {
    state.SkipWithError("large-head setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_large_head_physical prior{};
    nalloc_large_head_stamp activation{};
    nalloc_large_head_fields observed{};
    nalloc_large_head_stamp retiring{};
    bool succeeded =
        nalloc_large_head_begin_activate(record, nalloc_large_zone_id_make(0U),
                                         &prior,
                                         &activation) == NALLOC_LARGE_HEAD_OK &&
        nalloc_large_head_publish_live(
            record, activation, benchmark_fields()) == NALLOC_LARGE_HEAD_OK &&
        nalloc_large_head_begin_retire(record, &observed, &retiring) ==
            NALLOC_LARGE_HEAD_OK;
    const nalloc_large_head_physical physical =
        retain
            ? nalloc_large_head_physical{observed.committed_pages, 0U,
                                         NALLOC_LARGE_HEAD_FLAG_COMMITTED, 0U}
            : nalloc_large_head_physical{};
    succeeded = succeeded &&
                nalloc_large_head_finish_retire(record, retiring, physical) ==
                    NALLOC_LARGE_HEAD_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void large_head_fresh_lifetime(benchmark::State &state) {
  large_head_lifetime(state, false);
}

void large_head_retained_lifetime(benchmark::State &state) {
  large_head_lifetime(state, true);
}

void large_head_live_snapshot(benchmark::State &state) {
  nalloc_large_head_record *const record = reset_large_head(2U);
  nalloc_large_head_physical prior{};
  nalloc_large_head_stamp stamp{};
  if (record == nullptr ||
      nalloc_large_head_begin_activate(record, nalloc_large_zone_id_make(0U),
                                       &prior,
                                       &stamp) != NALLOC_LARGE_HEAD_OK ||
      nalloc_large_head_publish_live(record, stamp, benchmark_fields()) !=
          NALLOC_LARGE_HEAD_OK) {
    state.SkipWithError("large-head live setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_large_head_snapshot snapshot{};
    bool read = nalloc_large_head_snapshot_read(record, &snapshot);
    benchmark::DoNotOptimize(read);
    benchmark::DoNotOptimize(snapshot.raw);
  }
}

BENCHMARK(large_head_fresh_lifetime);
BENCHMARK(large_head_retained_lifetime);
BENCHMARK(large_head_live_snapshot);

} // namespace
