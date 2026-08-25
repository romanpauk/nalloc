#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/large_descriptor.h"
#include "nalloc/internal/large_runtime.h"

namespace {

class LargeRuntimeFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    pages_ = static_cast<std::uint32_t>(state.range(0));
    if (backend_ == nullptr || pages_ == 0U ||
        pages_ > NALLOC_LARGE_DESCRIPTOR_PAGE_COUNT_MAX ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_large_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
      return;
    }
    runtime_ = {&layout_, &pool_, backend_};
    size_ = static_cast<std::size_t>(pages_) * layout_.page_size;
    ready_ =
        nalloc_large_runtime_is_canonical(&runtime_) &&
        nalloc_large_allocate(&runtime_, nalloc_owner_token_make(1U),
                              nalloc_large_group_id_make(0U),
                              nalloc_extent_id_make(0U), size_,
                              layout_.page_size, &address_)
                .outcome == NALLOC_LARGE_OK &&
        nalloc_large_deallocate(&runtime_, address_).outcome == NALLOC_LARGE_OK;
  }

  void TearDown(const benchmark::State &) override {
    if (live_) {
      benchmark::DoNotOptimize(nalloc_large_deallocate(&runtime_, address_));
    }
    if (nalloc_large_pool_has_reservation(&pool_)) {
      benchmark::DoNotOptimize(nalloc_large_pool_release(backend_, &pool_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_large_pool pool_{};
  nalloc_large_runtime runtime_{};
  std::uintptr_t address_{};
  std::size_t size_{};
  std::uint32_t pages_{};
  bool ready_{};
  bool live_{};
};

BENCHMARK_DEFINE_F(LargeRuntimeFixture, retained_allocate_free)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("large-runtime setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const nalloc_large_result allocated = nalloc_large_allocate(
        &runtime_, nalloc_owner_token_make(1U), nalloc_large_group_id_make(0U),
        nalloc_extent_id_make(0U), size_, layout_.page_size, &address_);
    live_ = allocated.outcome == NALLOC_LARGE_OK;
    benchmark::DoNotOptimize(address_);
    const nalloc_large_result freed =
        live_ ? nalloc_large_deallocate(&runtime_, address_)
              : nalloc_large_result{NALLOC_LARGE_INVALID,
                                    NALLOC_VM_INVALID_ARGUMENT};
    live_ = freed.outcome != NALLOC_LARGE_OK;
    if (allocated.outcome != NALLOC_LARGE_OK ||
        freed.outcome != NALLOC_LARGE_OK) {
      state.SkipWithError("large retained lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(size_));
}

BENCHMARK_REGISTER_F(LargeRuntimeFixture, retained_allocate_free)
    ->Arg(64)
    ->Arg(256)
    ->Arg(512)
    ->Arg(8192)
    ->Arg(NALLOC_LARGE_DESCRIPTOR_PAGE_COUNT_MAX);

} // namespace
