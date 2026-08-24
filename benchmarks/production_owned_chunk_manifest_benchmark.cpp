#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/owned_chunk_manifest.h"
#include "nalloc/internal/owner_registry.h"
#include "test-support/owned_chunk_manifests.h"
#include "test-support/owner_registry_records.h"

namespace {

constexpr std::uint32_t chunk_limit = UINT32_C(1) << 23U;

nalloc_geometry_layout manifest_layout() {
  nalloc_geometry_layout layout{};
  layout.geometry.chunk_count = chunk_limit;
  layout.geometry.page_count = UINT32_MAX;
  layout.page_size = NALLOC_MIN_PAGE_SIZE;
  return layout;
}

nalloc_page_arena full_arena(nalloc_owner_token owner) {
  nalloc_page_arena arena{};
  if (!nalloc_page_arena_initialize(&arena, owner)) {
    return arena;
  }
  for (std::uint8_t index = 0U; index < NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
       ++index) {
    arena.entries[index] = {
        nalloc_chunk_id_make(static_cast<std::uint32_t>(index * 4099U)),
        static_cast<std::uint32_t>(index + 1U),
    };
  }
  arena.chunk_count = NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
  arena.cursor = 7U;
  arena.described_chunk_mask = UINT8_C(0xa5);
  return arena;
}

void owned_chunk_manifest_publish_full(benchmark::State &state) {
  const nalloc_geometry_layout layout = manifest_layout();
  const nalloc_page_arena arena =
      full_arena(nalloc_owner_token_make(UINT32_C(101)));
  nalloc_owned_chunk_manifest *const manifest =
      nalloc_test_owned_chunk_manifest(0U);
  if (manifest == nullptr || !nalloc_test_owned_chunk_manifest_reset(0U)) {
    state.SkipWithError("owned-chunk manifest setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool published =
        nalloc_owned_chunk_manifest_publish(manifest, &arena, &layout);
    benchmark::DoNotOptimize(published);
    benchmark::ClobberMemory();
  }
}

void owned_chunk_manifest_restore_full(benchmark::State &state) {
  const nalloc_geometry_layout layout = manifest_layout();
  const nalloc_owner_token owner = nalloc_owner_token_make(UINT32_C(102));
  const nalloc_page_arena arena = full_arena(owner);
  nalloc_owned_chunk_manifest *const manifest =
      nalloc_test_owned_chunk_manifest(1U);
  if (manifest == nullptr || !nalloc_test_owned_chunk_manifest_reset(1U) ||
      !nalloc_owned_chunk_manifest_publish(manifest, &arena, &layout)) {
    state.SkipWithError("owned-chunk manifest setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_page_arena restored{};
    bool succeeded = nalloc_owned_chunk_manifest_restore(manifest, owner,
                                                         &layout, &restored);
    benchmark::DoNotOptimize(succeeded);
    benchmark::DoNotOptimize(restored);
  }
}

void owned_chunk_manifest_registry_lifecycle(benchmark::State &state) {
  constexpr std::uint16_t slot = 193U;
  const nalloc_geometry_layout layout = manifest_layout();
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(slot);
  nalloc_owned_chunk_manifest *const manifest =
      nalloc_test_owned_chunk_manifest(2U);
  nalloc_owner_token owner{};
  if (record == nullptr || manifest == nullptr ||
      !nalloc_test_owner_registry_record_reset(slot) ||
      !nalloc_test_owned_chunk_manifest_reset(2U) ||
      nalloc_owner_registry_activate(record, slot, &owner) !=
          NALLOC_OWNER_REGISTRY_OK) {
    state.SkipWithError("owned-chunk manifest setup failed");
    return;
  }
  const nalloc_page_arena arena = full_arena(owner);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_page_arena restored{};
    bool succeeded =
        nalloc_owned_chunk_manifest_publish(manifest, &arena, &layout) &&
        nalloc_owner_registry_abandon(record, owner) ==
            NALLOC_OWNER_REGISTRY_OK &&
        nalloc_owner_registry_begin_adoption(record, owner) ==
            NALLOC_OWNER_REGISTRY_OK &&
        nalloc_owned_chunk_manifest_restore(manifest, owner, &layout,
                                            &restored) &&
        nalloc_owner_registry_publish_adopted(record, owner) ==
            NALLOC_OWNER_REGISTRY_OK;
    benchmark::DoNotOptimize(succeeded);
    benchmark::DoNotOptimize(restored);
  }
}

BENCHMARK(owned_chunk_manifest_publish_full);
BENCHMARK(owned_chunk_manifest_restore_full);
BENCHMARK(owned_chunk_manifest_registry_lifecycle);

} // namespace
