#include <array>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/chunk_directory.h"

namespace {

using ChunkRecords =
    std::array<nalloc_chunk_page_bitmap, NALLOC_CHUNK_DIRECTORY_CAPACITY>;

bool make_record(nalloc_chunk_page_bitmap &record, std::uint16_t free_pages) {
  if (!nalloc_chunk_page_bitmap_initialize(&record, NALLOC_CHUNK_PAGES,
                                           false)) {
    return false;
  }
  return free_pages == 0U ||
         nalloc_chunk_page_bitmap_release_run_checked(
             &record, nalloc_chunk_page_id_make(0U), free_pages);
}

bool initialize_directory(nalloc_chunk_directory &directory,
                          ChunkRecords &records) {
  return nalloc_chunk_directory_initialize(&directory, nalloc_chunk_id_make(0U),
                                           NALLOC_CHUNK_DIRECTORY_CAPACITY) &&
         make_record(records[0], NALLOC_CHUNK_PAGES) &&
         nalloc_chunk_directory_update(&directory, records.data(),
                                       nalloc_chunk_id_make(0U)) &&
         make_record(records[173], 300U) &&
         nalloc_chunk_directory_update(&directory, records.data(),
                                       nalloc_chunk_id_make(173U));
}

void production_chunk_directory_find_partial(benchmark::State &state) {
  nalloc_chunk_directory directory{};
  ChunkRecords records{};
  if (!initialize_directory(directory, records)) {
    state.SkipWithError("directory initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    bool found =
        nalloc_chunk_directory_find(&directory, records.data(), 128U, &chunk);
    benchmark::DoNotOptimize(found);
    benchmark::DoNotOptimize(chunk.value);
  }
}

void production_chunk_directory_find_empty(benchmark::State &state) {
  nalloc_chunk_directory directory{};
  ChunkRecords records{};
  if (!initialize_directory(directory, records)) {
    state.SkipWithError("directory initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    bool found =
        nalloc_chunk_directory_find(&directory, records.data(), 512U, &chunk);
    benchmark::DoNotOptimize(found);
    benchmark::DoNotOptimize(chunk.value);
  }
}

void production_chunk_directory_update_partial(benchmark::State &state) {
  nalloc_chunk_directory directory{};
  ChunkRecords records{};
  if (!initialize_directory(directory, records)) {
    state.SkipWithError("directory initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool updated = nalloc_chunk_directory_update(&directory, records.data(),
                                                 nalloc_chunk_id_make(173U));
    benchmark::DoNotOptimize(updated);
  }
}

void production_hierarchical_bitmap_find(benchmark::State &state) {
  nalloc_hierarchical_bitmap bitmap{};
  if (!nalloc_hierarchical_bitmap_initialize(
          &bitmap, NALLOC_HIERARCHICAL_BITMAP_CAPACITY) ||
      !nalloc_hierarchical_bitmap_set(&bitmap, 197U)) {
    state.SkipWithError("hierarchical bitmap initialization failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uint16_t bit = UINT16_MAX;
    bool found = nalloc_hierarchical_bitmap_find_at_or_after(&bitmap, 0U, &bit);
    benchmark::DoNotOptimize(found);
    benchmark::DoNotOptimize(bit);
  }
}

BENCHMARK(production_chunk_directory_find_partial);
BENCHMARK(production_chunk_directory_find_empty);
BENCHMARK(production_chunk_directory_update_partial);
BENCHMARK(production_hierarchical_bitmap_find);

} // namespace
