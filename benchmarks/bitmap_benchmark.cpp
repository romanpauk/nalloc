#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "experiments/bitmaps/bitmap_model.h"

namespace {

void local_allocate_free_batch(benchmark::State &state) {
  const auto slot_count = static_cast<std::uint16_t>(state.range(0));
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(5U);
  if (!nalloc_bitmap_reset(context, slot_count, true)) {
    state.SkipWithError("bitmap reset failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    for (std::uint16_t expected = 0; expected < slot_count; ++expected) {
      std::uint16_t slot = 0;
      bool allocated = nalloc_bitmap_local_allocate(context, &slot);
      benchmark::DoNotOptimize(allocated);
      benchmark::DoNotOptimize(slot);
    }
    for (std::uint16_t slot = 0; slot < slot_count; ++slot) {
      bool returned = nalloc_bitmap_local_free(context, slot);
      benchmark::DoNotOptimize(returned);
    }
  }
  state.SetItemsProcessed(state.iterations() * slot_count);
}

void local_allocate_free_recycle(benchmark::State &state) {
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(6U);
  if (!nalloc_bitmap_reset(context, 64U, true)) {
    state.SkipWithError("bitmap reset failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uint16_t slot = 0;
    bool allocated = nalloc_bitmap_local_allocate(context, &slot);
    bool returned = nalloc_bitmap_local_free(context, slot);
    benchmark::DoNotOptimize(allocated);
    benchmark::DoNotOptimize(returned);
    benchmark::DoNotOptimize(slot);
  }
}

void remote_drain_empty(benchmark::State &state) {
  const auto slot_count = static_cast<std::uint16_t>(state.range(0));
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(7U);
  if (!nalloc_bitmap_reset(context, slot_count, false)) {
    state.SkipWithError("bitmap reset failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_bitmap_drain_packed_fast(context);
  }
}

void remote_round_trip(benchmark::State &state) {
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(7U);
  if (!nalloc_bitmap_reset(context, 256U, false)) {
    state.SkipWithError("bitmap reset failed");
    return;
  }
  std::uint16_t slot = 0;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_bitmap_remote_return_packed_fast(context, slot);
    nalloc_bitmap_drain_packed_fast(context);
    std::uint16_t allocated_slot = 0;
    bool allocated = nalloc_bitmap_local_allocate(context, &allocated_slot);
    benchmark::DoNotOptimize(allocated);
    benchmark::DoNotOptimize(allocated_slot);
    slot = static_cast<std::uint16_t>((slot + 64U) & 255U);
  }
}

void run_remote_contention(benchmark::State &state,
                           nalloc_remote_bitmap_layout layout,
                           bool spread_words, std::uint32_t context_id) {
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(context_id);
  std::uint32_t iteration_index = 0;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::uint32_t word =
        spread_words ? static_cast<std::uint32_t>(state.thread_index()) & 3U
                     : 0U;
    const std::uint32_t bit =
        (iteration_index + static_cast<std::uint32_t>(state.thread_index())) &
        63U;
    const auto slot = static_cast<std::uint16_t>(word * 64U + bit);
    if (layout == NALLOC_REMOTE_BITMAP_PACKED) {
      nalloc_bitmap_remote_return_packed_fast(context, slot);
    } else {
      nalloc_bitmap_remote_return_split_fast(context, slot);
    }
    ++iteration_index;
  }
  state.SetItemsProcessed(state.iterations());
}

void remote_contention_packed_one_word(benchmark::State &state) {
  run_remote_contention(state, NALLOC_REMOTE_BITMAP_PACKED, false, 8U);
}

void remote_contention_packed_four_words(benchmark::State &state) {
  run_remote_contention(state, NALLOC_REMOTE_BITMAP_PACKED, true, 9U);
}

void remote_contention_split_four_words(benchmark::State &state) {
  run_remote_contention(state, NALLOC_REMOTE_BITMAP_SPLIT, true, 10U);
}

BENCHMARK(local_allocate_free_batch)->Arg(64)->Arg(128)->Arg(192)->Arg(256);
BENCHMARK(local_allocate_free_recycle);
BENCHMARK(remote_drain_empty)->Arg(64)->Arg(128)->Arg(192)->Arg(256);
BENCHMARK(remote_round_trip);

#define NALLOC_REMOTE_THREAD_COUNTS()                                          \
  Threads(1)->Threads(2)->Threads(4)->Threads(8)->Threads(16)->UseRealTime()

BENCHMARK(remote_contention_packed_one_word)->NALLOC_REMOTE_THREAD_COUNTS();
BENCHMARK(remote_contention_packed_four_words)->NALLOC_REMOTE_THREAD_COUNTS();
BENCHMARK(remote_contention_split_four_words)->NALLOC_REMOTE_THREAD_COUNTS();

#undef NALLOC_REMOTE_THREAD_COUNTS

} // namespace
