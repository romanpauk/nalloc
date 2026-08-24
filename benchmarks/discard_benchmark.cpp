#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "experiments/vm/discard_model.h"

namespace {

bool create_region(benchmark::State &state, nalloc_discard_region *region,
                   std::size_t *bytes) {
  const std::size_t page_size = nalloc_system_page_size();
  const auto page_count = static_cast<std::size_t>(state.range(1));
  if (page_size == 0U || page_count > SIZE_MAX / page_size) {
    state.SkipWithError("invalid page geometry");
    return false;
  }
  *bytes = page_count * page_size;
  if (!nalloc_discard_region_create(*bytes, region)) {
    state.SkipWithError("region creation failed");
    return false;
  }
  return true;
}

void discard_advice(benchmark::State &state) {
  const auto mode = static_cast<nalloc_discard_mode>(state.range(0));
  nalloc_discard_region region{};
  std::size_t bytes = 0U;
  if (!create_region(state, &region, &bytes)) {
    return;
  }

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    const bool filled =
        nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN);
    state.ResumeTiming();
    int error_code = 0;
    if (!filled || !nalloc_discard_region_apply(&region, mode, &error_code)) {
      state.SkipWithError("discard operation unsupported or failed");
      break;
    }
  }
  nalloc_discard_region_destroy(&region);
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(bytes));
}

void discard_and_inspect(benchmark::State &state) {
  const auto mode = static_cast<nalloc_discard_mode>(state.range(0));
  nalloc_discard_region region{};
  std::size_t bytes = 0U;
  if (!create_region(state, &region, &bytes)) {
    return;
  }

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    const bool filled =
        nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN);
    state.ResumeTiming();
    int error_code = 0;
    nalloc_content_observation content{};
    if (!filled || !nalloc_discard_region_apply(&region, mode, &error_code) ||
        !nalloc_discard_region_retouch(
            &region,
            nalloc_retouch_pattern{NALLOC_DISCARD_PATTERN,
                                   NALLOC_DISCARD_RETOUCH_PATTERN},
            &content)) {
      state.SkipWithError("discard/refault operation unsupported or failed");
      break;
    }
    benchmark::DoNotOptimize(content);
  }
  nalloc_discard_region_destroy(&region);
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(bytes));
}

void inspect_refault_only(benchmark::State &state) {
  const auto mode = static_cast<nalloc_discard_mode>(state.range(0));
  nalloc_discard_region region{};
  std::size_t bytes = 0U;
  if (!create_region(state, &region, &bytes)) {
    return;
  }

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    int error_code = 0;
    const bool prepared =
        nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN) &&
        nalloc_discard_region_apply(&region, mode, &error_code);
    state.ResumeTiming();
    nalloc_content_observation content{};
    if (!prepared || !nalloc_discard_region_retouch(
                         &region,
                         nalloc_retouch_pattern{NALLOC_DISCARD_PATTERN,
                                                NALLOC_DISCARD_RETOUCH_PATTERN},
                         &content)) {
      state.SkipWithError("refault operation unsupported or failed");
      break;
    }
    benchmark::DoNotOptimize(content);
  }
  nalloc_discard_region_destroy(&region);
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(bytes));
}

void write_refault_only(benchmark::State &state) {
  const auto mode = static_cast<nalloc_discard_mode>(state.range(0));
  nalloc_discard_region region{};
  std::size_t bytes = 0U;
  if (!create_region(state, &region, &bytes)) {
    return;
  }

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    int error_code = 0;
    const bool prepared =
        nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN) &&
        nalloc_discard_region_apply(&region, mode, &error_code);
    state.ResumeTiming();
    std::size_t page_count = 0U;
    if (!prepared ||
        !nalloc_discard_region_write_pages(
            &region, NALLOC_DISCARD_RETOUCH_PATTERN, &page_count)) {
      state.SkipWithError("write refault operation unsupported or failed");
      break;
    }
    benchmark::DoNotOptimize(page_count);
  }
  nalloc_discard_region_destroy(&region);
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(bytes));
}

void register_page_counts(benchmark::Benchmark *value, bool include_retain) {
  constexpr std::int64_t page_counts[] = {1, 16, 512};
  for (const std::int64_t page_count : page_counts) {
    if (include_retain) {
      value->Args({NALLOC_DISCARD_RETAIN, page_count});
    }
    value->Args({NALLOC_DISCARD_LAZY, page_count});
    value->Args({NALLOC_DISCARD_EAGER, page_count});
  }
}

BENCHMARK(discard_advice)->Apply([](benchmark::Benchmark *value) {
  register_page_counts(value, false);
});
BENCHMARK(discard_and_inspect)->Apply([](benchmark::Benchmark *value) {
  register_page_counts(value, true);
});
BENCHMARK(inspect_refault_only)->Apply([](benchmark::Benchmark *value) {
  register_page_counts(value, true);
});
BENCHMARK(write_refault_only)->Apply([](benchmark::Benchmark *value) {
  register_page_counts(value, true);
});

} // namespace
