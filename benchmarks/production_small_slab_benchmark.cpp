#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/small_slab.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t benchmark_group_count = 1U;
constexpr std::uint32_t benchmark_owner_value = 47U;

bool reset_claim_plane() {
  return nalloc_test_chunk_claim_group_reset(0U, nalloc_chunk_id_make(0U),
                                             NALLOC_CHUNK_CLAIM_CAPACITY) &&
         nalloc_test_chunk_claim_directory_reset(0U, benchmark_group_count);
}

class SmallSlabFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    const auto class_value = static_cast<std::uint8_t>(state.range(0));
    size_class_ = nalloc_class_id_make(class_value);
    if (backend_ == nullptr || !reset_claim_plane() ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(
            &arena_, nalloc_owner_token_make(benchmark_owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    ready_ = nalloc_page_arena_acquire_chunk(
                 &arena_, nalloc_test_chunk_claim_directory(),
                 nalloc_test_chunk_claim_groups(), benchmark_group_count,
                 &layout_, backend_, 0U, 0U, benchmark_group_count, &chunk)
                     .outcome == NALLOC_PAGE_ARENA_OK &&
             nalloc_small_slab_create(&arena_, &layout_, backend_, size_class_,
                                      0U, &anchor_)
                     .outcome == NALLOC_SMALL_SLAB_OK;
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      benchmark::DoNotOptimize(nalloc_small_slab_retire_empty(
          &arena_, &layout_, size_class_, anchor_));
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
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  nalloc_page_id anchor_{nalloc_page_id_invalid()};
  bool ready_{};
};

BENCHMARK_DEFINE_F(SmallSlabFixture, local_allocate_return)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform slab setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const bool allocated = nalloc_small_slab_allocate_local(
        &layout_, size_class_, anchor_, &address);
    benchmark::DoNotOptimize(address);
    if (!allocated) {
      state.SkipWithError("local slab allocation failed");
      break;
    }
    nalloc_small_slab_return_local(&layout_, size_class_, anchor_, address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(SmallSlabFixture, local_allocate_return_try)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform slab setup failed");
    return;
  }
  const nalloc_owner_token owner =
      nalloc_owner_token_make(benchmark_owner_value);
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const bool allocated = nalloc_small_slab_try_allocate_local(
        &layout_, owner, size_class_, anchor_, &address);
    const bool returned = allocated && nalloc_small_slab_try_return_local(
                                           &layout_, owner, address);
    benchmark::DoNotOptimize(address);
    if (!returned) {
      state.SkipWithError("validating local slab operation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(SmallSlabFixture, local_allocate_cached_return)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform slab setup failed");
    return;
  }
  nalloc_small_slab_return_lane lane{};
  nalloc_small_slab_return_lane_bind(&lane, &layout_, size_class_, anchor_);
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const bool allocated = nalloc_small_slab_allocate_local(
        &layout_, size_class_, anchor_, &address);
    benchmark::DoNotOptimize(address);
    const bool returned =
        allocated && nalloc_small_slab_return_lane_try(&lane, address);
    if (!returned) {
      state.SkipWithError("cached local slab operation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(SmallSlabFixture, class_cursor_allocate_return)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform slab setup failed");
    return;
  }
  nalloc_small_class_cursor cursor{};
  nalloc_small_class_cursor_bind(&cursor, &layout_, size_class_, anchor_);
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const bool allocated =
        nalloc_small_class_cursor_allocate(&cursor, &address);
    benchmark::DoNotOptimize(address);
    const bool returned =
        allocated && nalloc_small_class_cursor_return(&cursor, address);
    if (!returned) {
      state.SkipWithError("class cursor operation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallSlabFixture, local_allocate_return)
    ->Arg(0)
    ->Arg(2)
    ->Arg(3)
    ->Arg(4)
    ->Arg(15)
    ->Arg(17)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);
BENCHMARK_REGISTER_F(SmallSlabFixture, local_allocate_cached_return)
    ->Arg(0)
    ->Arg(2)
    ->Arg(3)
    ->Arg(4)
    ->Arg(15)
    ->Arg(17)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);
BENCHMARK_REGISTER_F(SmallSlabFixture, class_cursor_allocate_return)
    ->Arg(0)
    ->Arg(3)
    ->Arg(17)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);
BENCHMARK_REGISTER_F(SmallSlabFixture, local_allocate_return_try)->Arg(3);

} // namespace
