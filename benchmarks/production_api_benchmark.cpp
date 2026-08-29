#include <benchmark/benchmark.h>

#include <cstddef>

#include "nalloc/nalloc.h"

namespace {

void aligned_allocate_free(benchmark::State &state) {
  const auto size = static_cast<std::size_t>(state.range(0));
  const auto alignment = static_cast<std::size_t>(state.range(1));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    void *pointer = nalloc_aligned_alloc(alignment, size);
    benchmark::DoNotOptimize(pointer);
    if (pointer == nullptr) {
      state.SkipWithError("nalloc aligned_alloc failed");
      break;
    }
    nalloc_free(pointer);
  }
  state.SetItemsProcessed(state.iterations());
}

void posix_memalign_free(benchmark::State &state) {
  const auto size = static_cast<std::size_t>(state.range(0));
  const auto alignment = static_cast<std::size_t>(state.range(1));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    void *pointer = nullptr;
    const int result = nalloc_posix_memalign(&pointer, alignment, size);
    benchmark::DoNotOptimize(pointer);
    if (result != 0) {
      state.SkipWithError("nalloc posix_memalign failed");
      break;
    }
    nalloc_free(pointer);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK(aligned_allocate_free)
    ->Args({64, 64})
    ->Args({8192, 4096})
    ->Args({36864, 4096});
BENCHMARK(posix_memalign_free)
    ->Args({65, 64})
    ->Args({32769, 4096})
    ->Args({65, 8192});

} // namespace
