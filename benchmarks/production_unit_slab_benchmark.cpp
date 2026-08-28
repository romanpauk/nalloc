#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/unit_slab.h"

namespace {

struct alignas(NALLOC_CACHE_LINE_BYTES) RemoteStorage {
  std::array<std::byte, NALLOC_CACHE_LINE_BYTES> bytes{};

  nalloc_unit_slab_remote_returns *get() {
    return reinterpret_cast<nalloc_unit_slab_remote_returns *>(bytes.data());
  }
};

void production_unit_slab_variable_consume(benchmark::State &state) {
  const auto page_count = static_cast<std::uint16_t>(state.range(0));
  const std::uint16_t allocations =
      static_cast<std::uint16_t>(NALLOC_UNIT_SLAB_MAX_CELLS / page_count);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_unit_slab_active active{nalloc_page_id_make(UINT32_C(4096)),
                                   NALLOC_UNIT_SLAB_MAX_CELLS};
    for (std::uint16_t allocation = 0U; allocation < allocations;
         ++allocation) {
      nalloc_page_id first = nalloc_page_id_invalid();
      bool consumed =
          nalloc_unit_slab_consume_unchecked(&active, page_count, &first);
      benchmark::DoNotOptimize(consumed);
      benchmark::DoNotOptimize(first.value);
    }
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * allocations);
}

void production_unit_slab_local_return_batch(benchmark::State &state) {
  nalloc_unit_slab_local_returns local{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    local = {};
    for (std::uint16_t cell = 0U; cell < NALLOC_UNIT_SLAB_MAX_CELLS; ++cell) {
      nalloc_unit_slab_return_local_unchecked(&local, cell);
    }
    benchmark::DoNotOptimize(local.returned_words);
  }
  state.SetItemsProcessed(state.iterations() * NALLOC_UNIT_SLAB_MAX_CELLS);
}

void production_unit_slab_remote_return_and_drain_batch(
    benchmark::State &state) {
  RemoteStorage storage{};
  nalloc_unit_slab_remote_returns *const remote = storage.get();
  nalloc_remote_bitmap_initialize(remote);
  nalloc_unit_slab_local_returns local{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    for (std::uint16_t cell = 0U; cell < NALLOC_UNIT_SLAB_MAX_CELLS; ++cell) {
      nalloc_unit_slab_return_remote_unchecked(remote, cell);
    }
    std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> returned{};
    nalloc_unit_slab_drain_summary drained{};
    bool ok = nalloc_unit_slab_drain_checked(
        &local, remote, NALLOC_UNIT_SLAB_MAX_CELLS, returned.data(), &drained);
    benchmark::DoNotOptimize(ok);
    benchmark::DoNotOptimize(returned.data());
  }
  state.SetItemsProcessed(state.iterations() * NALLOC_UNIT_SLAB_MAX_CELLS);
}

void production_unit_slab_fixed_consume_return(benchmark::State &state) {
  nalloc_local_bitmap local{};
  if (!nalloc_local_bitmap_initialize(&local, 4U, true)) {
    state.SkipWithError("fixed unit-slab setup failed");
    return;
  }
  nalloc_slot_id warm = nalloc_slot_id_invalid();
  if (!nalloc_local_bitmap_allocate_transition(&local, &warm)) {
    state.SkipWithError("fixed unit-slab preparation failed");
    return;
  }
  nalloc_unit_slab_return_fixed_local_unchecked(&local, warm);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_slot_id cell = nalloc_slot_id_invalid();
    const bool allocated =
        nalloc_unit_slab_consume_fixed_unchecked(&local, &cell);
    benchmark::DoNotOptimize(cell.value);
    nalloc_unit_slab_return_fixed_local_unchecked(&local, cell);
    if (!allocated) {
      state.SkipWithError("fixed unit-slab prepared consume failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK(production_unit_slab_variable_consume)
    ->Arg(1)
    ->Arg(9)
    ->Arg(17)
    ->Arg(64)
    ->Arg(256);
BENCHMARK(production_unit_slab_local_return_batch);
BENCHMARK(production_unit_slab_remote_return_and_drain_batch);
BENCHMARK(production_unit_slab_fixed_consume_return);

} // namespace
