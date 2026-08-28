#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/slab.h"

namespace {

struct alignas(NALLOC_CACHE_LINE_BYTES) RemoteStorage {
  std::array<std::byte, NALLOC_CACHE_LINE_BYTES> bytes{};

  nalloc_slab_remote_returns *get() {
    return reinterpret_cast<nalloc_slab_remote_returns *>(bytes.data());
  }
};

void production_slab_variable_consume(benchmark::State &state) {
  const auto page_count = static_cast<std::uint16_t>(state.range(0));
  const std::uint16_t allocations =
      static_cast<std::uint16_t>(NALLOC_SLAB_MAX_SLOTS / page_count);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_slab_cursor active{nalloc_page_id_make(UINT32_C(4096)),
                              NALLOC_SLAB_MAX_SLOTS};
    for (std::uint16_t allocation = 0U; allocation < allocations;
         ++allocation) {
      nalloc_page_id first = nalloc_page_id_invalid();
      bool consumed = nalloc_slab_take_slots(&active, page_count, &first);
      benchmark::DoNotOptimize(consumed);
      benchmark::DoNotOptimize(first.value);
    }
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * allocations);
}

void production_slab_local_return_batch(benchmark::State &state) {
  nalloc_slab_local_returns local{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    local = {};
    for (std::uint16_t slot = 0U; slot < NALLOC_SLAB_MAX_SLOTS; ++slot) {
      nalloc_slab_return_local(&local, slot);
    }
    benchmark::DoNotOptimize(local.returned_words);
  }
  state.SetItemsProcessed(state.iterations() * NALLOC_SLAB_MAX_SLOTS);
}

void production_slab_remote_return_and_drain_batch(benchmark::State &state) {
  RemoteStorage storage{};
  nalloc_slab_remote_returns *const remote = storage.get();
  nalloc_remote_bitmap_initialize(remote);
  nalloc_slab_local_returns local{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    for (std::uint16_t slot = 0U; slot < NALLOC_SLAB_MAX_SLOTS; ++slot) {
      nalloc_slab_return_remote(remote, slot);
    }
    std::array<std::uint64_t, NALLOC_SLAB_WORDS> returned{};
    nalloc_slab_drain_summary drained{};
    bool ok = nalloc_slab_try_drain(&local, remote, NALLOC_SLAB_MAX_SLOTS,
                                    returned.data(), &drained);
    benchmark::DoNotOptimize(ok);
    benchmark::DoNotOptimize(returned.data());
  }
  state.SetItemsProcessed(state.iterations() * NALLOC_SLAB_MAX_SLOTS);
}

void production_slab_fixed_consume_return(benchmark::State &state) {
  nalloc_local_bitmap local{};
  if (!nalloc_local_bitmap_initialize(&local, 4U, true)) {
    state.SkipWithError("fixed slab setup failed");
    return;
  }
  nalloc_slot_id warm = nalloc_slot_id_invalid();
  if (!nalloc_local_bitmap_allocate_transition(&local, &warm)) {
    state.SkipWithError("fixed slab preparation failed");
    return;
  }
  nalloc_slab_return_slot_local(&local, warm);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_slot_id slot = nalloc_slot_id_invalid();
    const bool allocated = nalloc_slab_take_slot(&local, &slot);
    benchmark::DoNotOptimize(slot.value);
    nalloc_slab_return_slot_local(&local, slot);
    if (!allocated) {
      state.SkipWithError("fixed slab cached consume failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK(production_slab_variable_consume)
    ->Arg(1)
    ->Arg(9)
    ->Arg(17)
    ->Arg(64)
    ->Arg(256);
BENCHMARK(production_slab_local_return_batch);
BENCHMARK(production_slab_remote_return_and_drain_batch);
BENCHMARK(production_slab_fixed_consume_return);

} // namespace
