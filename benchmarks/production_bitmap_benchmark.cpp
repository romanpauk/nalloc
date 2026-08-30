#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/bitmap.h"
#include "test-support/bitmap_records.h"

namespace {

void production_local_allocate_return_batch(benchmark::State &state) {
  const auto slot_count = static_cast<std::uint16_t>(state.range(0));
  nalloc_local_bitmap local{};
  if (!nalloc_local_bitmap_initialize(&local, slot_count, true)) {
    state.SkipWithError("local bitmap initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    for (std::uint16_t index = 0U; index < slot_count; ++index) {
      nalloc_slot_id slot = nalloc_slot_id_invalid();
      bool allocated = nalloc_local_bitmap_allocate(&local, &slot);
      benchmark::DoNotOptimize(allocated);
      benchmark::DoNotOptimize(slot.value);
    }
    for (std::uint16_t slot = 0U; slot < slot_count; ++slot) {
      nalloc_local_bitmap_return(&local, nalloc_slot_id_make(slot));
    }
  }
  state.SetItemsProcessed(state.iterations() * slot_count);
}

void production_local_allocate_return_recycle(benchmark::State &state) {
  nalloc_local_bitmap local{};
  if (!nalloc_local_bitmap_initialize(&local, 64U, true)) {
    state.SkipWithError("local bitmap initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_slot_id slot = nalloc_slot_id_invalid();
    bool allocated = nalloc_local_bitmap_allocate(&local, &slot);
    nalloc_local_bitmap_return(&local, slot);
    benchmark::DoNotOptimize(allocated);
    benchmark::DoNotOptimize(slot.value);
  }
}

void production_local_fragmented_batch(benchmark::State &state) {
  constexpr std::uint16_t slot_count = 256U;
  constexpr std::uint16_t returned_count = slot_count / 2U;
  nalloc_local_bitmap local{};
  if (!nalloc_local_bitmap_initialize(&local, slot_count, false)) {
    state.SkipWithError("local bitmap initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    for (std::uint16_t slot = 0U; slot < slot_count; slot += 2U) {
      nalloc_local_bitmap_return(&local, nalloc_slot_id_make(slot));
    }
    for (std::uint16_t index = 0U; index < returned_count; ++index) {
      nalloc_slot_id slot = nalloc_slot_id_invalid();
      bool allocated = nalloc_local_bitmap_allocate(&local, &slot);
      benchmark::DoNotOptimize(allocated);
      benchmark::DoNotOptimize(slot.value);
    }
  }
  state.SetItemsProcessed(state.iterations() * returned_count);
}

void production_remote_return(benchmark::State &state) {
  if (!nalloc_test_bitmap_records_reset(4U, 256U, false)) {
    state.SkipWithError("remote bitmap initialization failed");
    return;
  }
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(4U);
  std::uint16_t slot = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_remote_bitmap_return(remote, nalloc_slot_id_make(slot));
    slot = static_cast<std::uint16_t>((slot + 67U) & 255U);
  }
}

void production_remote_drain_empty(benchmark::State &state) {
  const auto slot_count = static_cast<std::uint16_t>(state.range(0));
  if (!nalloc_test_bitmap_records_reset(5U, slot_count, false)) {
    state.SkipWithError("local bitmap initialization failed");
    return;
  }
  nalloc_local_bitmap *local = nalloc_test_local_bitmap(5U);
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(5U);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_remote_bitmap_drain(local, remote);
  }
}

void production_remote_round_trip(benchmark::State &state) {
  if (!nalloc_test_bitmap_records_reset(6U, 256U, false)) {
    state.SkipWithError("local bitmap initialization failed");
    return;
  }
  nalloc_local_bitmap *local = nalloc_test_local_bitmap(6U);
  nalloc_remote_bitmap *remote = nalloc_test_remote_bitmap(6U);
  std::uint16_t slot = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_remote_bitmap_return(remote, nalloc_slot_id_make(slot));
    nalloc_remote_bitmap_drain(local, remote);
    nalloc_slot_id allocated = nalloc_slot_id_invalid();
    bool did_allocate = nalloc_local_bitmap_allocate(local, &allocated);
    benchmark::DoNotOptimize(did_allocate);
    benchmark::DoNotOptimize(allocated.value);
    slot = static_cast<std::uint16_t>((slot + 64U) & 255U);
  }
}

BENCHMARK(production_local_allocate_return_batch)
    ->Arg(64)
    ->Arg(128)
    ->Arg(192)
    ->Arg(256);
BENCHMARK(production_local_allocate_return_recycle);
BENCHMARK(production_local_fragmented_batch);
BENCHMARK(production_remote_return);
BENCHMARK(production_remote_drain_empty)->Arg(64)->Arg(128)->Arg(192)->Arg(256);
BENCHMARK(production_remote_round_trip);

} // namespace
