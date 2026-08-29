#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/size_class.h"

namespace {

std::size_t next_request(std::uint32_t &state) {
  state = state * UINT32_C(1664525) + UINT32_C(1013904223);
  return static_cast<std::size_t>(state &
                                  (NALLOC_SIZE_CLASS_SMALL_LIMIT - 1U)) +
         1U;
}

void production_size_class_map_fast(benchmark::State &state) {
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(random_state);
    nalloc_class_id size_class = nalloc_size_class_map_small(request);
    benchmark::DoNotOptimize(size_class.value);
  }
}

void production_size_class_map_try(benchmark::State &state) {
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(random_state);
    nalloc_class_id size_class = nalloc_size_class_map(request);
    benchmark::DoNotOptimize(size_class.value);
  }
}

void production_size_class_map_or_sentinel(benchmark::State &state) {
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    random_state = random_state * UINT32_C(1664525) + UINT32_C(1013904223);
    const std::size_t request =
        static_cast<std::size_t>(random_state) &
        (static_cast<std::size_t>(NALLOC_SIZE_CLASS_SMALL_LIMIT) * 2U - 1U);
    nalloc_class_id size_class = nalloc_size_class_map_or_sentinel(request);
    benchmark::DoNotOptimize(size_class.value);
  }
}

void production_size_class_fixed_64(benchmark::State &state) {
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_class_id size_class = nalloc_size_class_map_small(64U);
    benchmark::DoNotOptimize(size_class.value);
  }
}

void production_size_class_record_route(benchmark::State &state) {
  std::uint32_t random_state = 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::size_t request = next_request(random_state);
    const nalloc_class_id size_class = nalloc_size_class_map_small(request);
    const nalloc_size_class_record *record =
        nalloc_size_class_record_for(size_class);
    std::uint32_t class_size = nalloc_size_class_size(record);
    std::uint32_t slab_bytes = nalloc_size_class_slab_bytes(record);
    std::uint16_t slots = nalloc_size_class_slot_count(record);
    std::uint64_t final_word_mask = record->final_word_mask;
    benchmark::DoNotOptimize(class_size);
    benchmark::DoNotOptimize(slab_bytes);
    benchmark::DoNotOptimize(slots);
    benchmark::DoNotOptimize(final_word_mask);
  }
}

void production_size_class_slot_quotient(benchmark::State &state) {
  const nalloc_size_class_record *record =
      nalloc_size_class_record_for(nalloc_class_id_make(29U));
  std::uint32_t slot = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::uint32_t offset = slot * nalloc_size_class_size(record);
    std::uint32_t quotient = nalloc_size_class_slot_from_offset(record, offset);
    benchmark::DoNotOptimize(quotient);
    slot = (slot + 1U) & 3U;
  }
}

BENCHMARK(production_size_class_map_fast);
BENCHMARK(production_size_class_map_try);
BENCHMARK(production_size_class_map_or_sentinel);
BENCHMARK(production_size_class_fixed_64);
BENCHMARK(production_size_class_record_route);
BENCHMARK(production_size_class_slot_quotient);

} // namespace
