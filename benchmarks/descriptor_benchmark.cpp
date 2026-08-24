#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry.h"

namespace {

void descriptor_slab_route(benchmark::State &state) {
  const nalloc_slab_descriptor_fields fields{
      nalloc_owner_token_make(UINT32_C(0x12345678)),
      nalloc_chunk_page_id_make(341U),
      nalloc_class_id_make(39U),
      91U,
      45U,
  };
  nalloc_page_descriptor descriptor{};
  benchmark::DoNotOptimize(
      nalloc_page_descriptor_make_slab(fields, &descriptor));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_page_kind kind = nalloc_page_descriptor_kind(descriptor);
    nalloc_class_id size_class = nalloc_page_descriptor_slab_class(descriptor);
    nalloc_chunk_page_id anchor =
        nalloc_page_descriptor_slab_anchor(descriptor);
    nalloc_page_id anchor_page =
        nalloc_geometry_page_id_in_same_chunk_unchecked(
            nalloc_page_id_make(UINT32_C(0x76543210)), anchor);
    nalloc_owner_token owner = nalloc_page_descriptor_slab_owner(descriptor);
    benchmark::DoNotOptimize(kind);
    benchmark::DoNotOptimize(size_class.value);
    benchmark::DoNotOptimize(anchor_page.value);
    benchmark::DoNotOptimize(owner.value);
    descriptor.bits += UINT64_C(1) << NALLOC_DESCRIPTOR_SLAB_OWNER_SHIFT;
  }
}

void descriptor_span_route(benchmark::State &state) {
  const nalloc_span_descriptor_fields fields{
      nalloc_page_id_make(UINT32_C(0x12345678)),
      UINT32_C(524287),
      UINT8_C(0xa5),
  };
  nalloc_page_descriptor descriptor{};
  benchmark::DoNotOptimize(
      nalloc_page_descriptor_make_page_run(fields, &descriptor));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_page_kind kind = nalloc_page_descriptor_kind(descriptor);
    nalloc_page_id anchor = nalloc_page_descriptor_span_anchor(descriptor);
    std::uint32_t page_count =
        nalloc_page_descriptor_span_page_count(descriptor);
    benchmark::DoNotOptimize(kind);
    benchmark::DoNotOptimize(anchor.value);
    benchmark::DoNotOptimize(page_count);
    descriptor.bits += UINT64_C(1) << NALLOC_DESCRIPTOR_SPAN_ANCHOR_SHIFT;
  }
}

void descriptor_validate_slab(benchmark::State &state) {
  const nalloc_slab_descriptor_fields fields{
      nalloc_owner_token_make(UINT32_C(0x12345678)),
      nalloc_chunk_page_id_make(341U),
      nalloc_class_id_make(39U),
      91U,
      45U,
  };
  nalloc_page_descriptor descriptor{};
  benchmark::DoNotOptimize(
      nalloc_page_descriptor_make_slab(fields, &descriptor));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool canonical = nalloc_page_descriptor_is_canonical(descriptor);
    benchmark::DoNotOptimize(canonical);
  }
}

BENCHMARK(descriptor_slab_route);
BENCHMARK(descriptor_span_route);
BENCHMARK(descriptor_validate_slab);

} // namespace
