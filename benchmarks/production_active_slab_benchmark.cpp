#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/active_slab.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t benchmark_group_count = 1U;
constexpr std::uint32_t benchmark_owner_value = 61U;

bool reset_claim_plane() {
  return nalloc_test_chunk_claim_group_reset(0U, nalloc_chunk_id_make(0U),
                                             NALLOC_CHUNK_CLAIM_CAPACITY) &&
         nalloc_test_chunk_claim_directory_reset(0U, benchmark_group_count);
}

class ActiveSlabFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    size_class_ =
        nalloc_class_id_make(static_cast<std::uint8_t>(state.range(0)));
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_active_slab_table_initialize(&table_) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(
            &arena_, nalloc_owner_token_make(benchmark_owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    std::uintptr_t object = 0U;
    ready_ =
        nalloc_page_arena_acquire_chunk(
            &arena_, nalloc_test_chunk_claim_directory(),
            nalloc_test_chunk_claim_groups(), benchmark_group_count, &layout_,
            backend_, 0U, 0U, benchmark_group_count, &chunk)
                .outcome == NALLOC_PAGE_ARENA_OK &&
        nalloc_active_slab_allocate_slow(&table_, &arena_, &layout_, backend_,
                                         size_class_, 0U, &object)
                .outcome == NALLOC_SLAB_OK &&
        nalloc_slab_return_local_checked(
            &layout_, nalloc_owner_token_make(benchmark_owner_value), object);
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      benchmark::DoNotOptimize(nalloc_active_slab_retire_empty(
          &table_, &arena_, &layout_, size_class_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_active_slab_table table_{};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  bool ready_{};
};

BENCHMARK_DEFINE_F(ActiveSlabFixture, allocate_return_unchecked)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform active slab setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const bool allocated = nalloc_active_slab_allocate_unchecked(
        &table_, &layout_, size_class_, &address);
    benchmark::DoNotOptimize(address);
    if (!allocated) {
      state.SkipWithError("active slab allocation failed");
      break;
    }
    nalloc_slab_return_local_unchecked(
        &layout_, size_class_, table_.by_class[size_class_.value], address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(ActiveSlabFixture, slow_reuse)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform active slab setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const nalloc_slab_result allocated = nalloc_active_slab_allocate_slow(
        &table_, &arena_, &layout_, backend_, size_class_, 0U, &address);
    benchmark::DoNotOptimize(address);
    if (allocated.outcome != NALLOC_SLAB_OK) {
      state.SkipWithError("active slab slow reuse failed");
      break;
    }
    nalloc_slab_return_local_unchecked(
        &layout_, size_class_, table_.by_class[size_class_.value], address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(ActiveSlabFixture, allocate_return_unchecked)
    ->Arg(0)
    ->Arg(3)
    ->Arg(15)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);
BENCHMARK_REGISTER_F(ActiveSlabFixture, slow_reuse)->Arg(3);

} // namespace
