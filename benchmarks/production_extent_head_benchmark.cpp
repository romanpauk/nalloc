#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/extent_head.h"
#include "test-support/extent_head_records.h"

namespace {

nalloc_extent_head_record *reset_extent_head(std::uint32_t index) {
  bool initialized = nalloc_test_extent_head_record_reset(index);
  benchmark::DoNotOptimize(initialized);
  return initialized ? nalloc_test_extent_head_record(index) : nullptr;
}

nalloc_extent_head_fields benchmark_fields() {
  return {UINT32_C(262144),
          UINT32_C(64),
          0U,
          16U,
          nalloc_extent_class_id_make(0U),
          NALLOC_EXTENT_HEAD_FLAG_COMMITTED,
          {0U, 0U, 0U}};
}

void extent_head_lifetime(benchmark::State &state, bool retain) {
  nalloc_extent_head_record *const record =
      reset_extent_head(retain ? UINT32_C(1) : UINT32_C(0));
  if (record == nullptr) {
    state.SkipWithError("extent-head setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_extent_head_physical prior{};
    nalloc_extent_head_stamp stamp{};
    nalloc_extent_head_fields observed{};
    nalloc_extent_head_stamp retiring{};
    bool succeeded =
        nalloc_extent_head_claim(record, nalloc_extent_class_id_make(0U),
                                 &prior, &stamp) == NALLOC_EXTENT_HEAD_OK &&
        nalloc_extent_head_publish_live(record, stamp, benchmark_fields()) ==
            NALLOC_EXTENT_HEAD_OK &&
        nalloc_extent_head_begin_retire(record, &observed, &retiring) ==
            NALLOC_EXTENT_HEAD_OK;
    const nalloc_extent_head_physical physical =
        retain
            ? nalloc_extent_head_physical{observed.committed_pages, 0U,
                                          NALLOC_EXTENT_HEAD_FLAG_COMMITTED, 0U}
            : nalloc_extent_head_physical{};
    succeeded = succeeded &&
                nalloc_extent_head_finish_retire(record, retiring, physical) ==
                    NALLOC_EXTENT_HEAD_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void extent_head_fresh_lifetime(benchmark::State &state) {
  extent_head_lifetime(state, false);
}

void extent_head_retained_lifetime(benchmark::State &state) {
  extent_head_lifetime(state, true);
}

void extent_head_live_snapshot(benchmark::State &state) {
  nalloc_extent_head_record *const record = reset_extent_head(2U);
  nalloc_extent_head_physical prior{};
  nalloc_extent_head_stamp stamp{};
  if (record == nullptr ||
      nalloc_extent_head_claim(record, nalloc_extent_class_id_make(0U), &prior,
                               &stamp) != NALLOC_EXTENT_HEAD_OK ||
      nalloc_extent_head_publish_live(record, stamp, benchmark_fields()) !=
          NALLOC_EXTENT_HEAD_OK) {
    state.SkipWithError("extent-head live setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_extent_head_snapshot snapshot{};
    bool read = nalloc_extent_head_snapshot_read(record, &snapshot);
    benchmark::DoNotOptimize(read);
    benchmark::DoNotOptimize(snapshot.raw);
  }
}

BENCHMARK(extent_head_fresh_lifetime);
BENCHMARK(extent_head_retained_lifetime);
BENCHMARK(extent_head_live_snapshot);

} // namespace
