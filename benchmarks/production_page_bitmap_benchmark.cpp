#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/page_bitmap.h"

namespace {

void production_page_bitmap_single_recycle(benchmark::State &state) {
  nalloc_chunk_page_bitmap bitmap{};
  if (!nalloc_chunk_page_bitmap_initialize(&bitmap, NALLOC_CHUNK_PAGES, true)) {
    state.SkipWithError("page bitmap initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_page_id page = nalloc_chunk_page_id_invalid();
    bool allocated = nalloc_chunk_page_bitmap_allocate(&bitmap, &page);
    bool released =
        nalloc_chunk_page_bitmap_release_run_checked(&bitmap, page, 1U);
    benchmark::DoNotOptimize(allocated);
    benchmark::DoNotOptimize(released);
    benchmark::DoNotOptimize(page.value);
  }
}

void production_page_bitmap_run_recycle(benchmark::State &state) {
  const auto page_count = static_cast<std::uint16_t>(state.range(0));
  nalloc_chunk_page_bitmap bitmap{};
  if (!nalloc_chunk_page_bitmap_initialize(&bitmap, NALLOC_CHUNK_PAGES, true)) {
    state.SkipWithError("page bitmap initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_page_id first = nalloc_chunk_page_id_invalid();
    bool allocated =
        nalloc_chunk_page_bitmap_allocate_run(&bitmap, page_count, &first);
    bool released = nalloc_chunk_page_bitmap_release_run_checked(&bitmap, first,
                                                                 page_count);
    benchmark::DoNotOptimize(allocated);
    benchmark::DoNotOptimize(released);
    benchmark::DoNotOptimize(first.value);
  }
}

void production_page_bitmap_allocate_all(benchmark::State &state) {
  nalloc_chunk_page_bitmap bitmap{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    benchmark::DoNotOptimize(
        nalloc_chunk_page_bitmap_initialize(&bitmap, NALLOC_CHUNK_PAGES, true));
    for (std::uint16_t page = 0U; page < NALLOC_CHUNK_PAGES; ++page) {
      nalloc_chunk_page_id allocated = nalloc_chunk_page_id_invalid();
      benchmark::DoNotOptimize(
          nalloc_chunk_page_bitmap_allocate(&bitmap, &allocated));
    }
  }
  state.SetItemsProcessed(state.iterations() * NALLOC_CHUNK_PAGES);
}

BENCHMARK(production_page_bitmap_single_recycle);
BENCHMARK(production_page_bitmap_run_recycle)
    ->Arg(1)
    ->Arg(4)
    ->Arg(16)
    ->Arg(64)
    ->Arg(65)
    ->Arg(256)
    ->Arg(512);
BENCHMARK(production_page_bitmap_allocate_all);

} // namespace
