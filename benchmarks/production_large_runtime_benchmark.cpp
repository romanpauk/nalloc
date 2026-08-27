#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/large_runtime.h"

namespace {

class LargeRunRuntimeFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    pages_ = static_cast<std::uint32_t>(state.range(0));
    if (backend_ == nullptr || pages_ == 0U ||
        pages_ > NALLOC_PREPARED_RUN_PAGE_COUNT_MAX ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_large_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_LARGE_POOL_BOOTSTRAP_READY ||
        !nalloc_large_run_active_initialize(&active_)) {
      return;
    }
    runtime_ = {&layout_, &pool_, backend_};
    size_ = static_cast<std::size_t>(pages_) * layout_.page_size - 1U;
    ready_ = nalloc_large_runtime_is_canonical(&runtime_) &&
             nalloc_large_run_allocate_transition(
                 &runtime_, owner_, &active_, pages_, size_, layout_.page_size,
                 &setup_address_)
                     .outcome == NALLOC_LARGE_OK;
    seed_ = active_;
    batch_ = static_cast<std::size_t>(active_.run.remaining_pages / pages_);
    if (batch_ > addresses_.size()) {
      batch_ = addresses_.size();
    }
    ready_ = ready_ && batch_ != 0U;
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      benchmark::DoNotOptimize(nalloc_large_run_deallocate_checked(
          &runtime_, owner_, setup_address_));
      for (std::size_t index = 0U; index < batch_; ++index) {
        benchmark::DoNotOptimize(nalloc_large_run_deallocate_checked(
            &runtime_, owner_, addresses_[index]));
      }
      bool has_live = false;
      benchmark::DoNotOptimize(nalloc_large_run_reconcile_owner(
          &runtime_, owner_, &active_, &has_live));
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
  nalloc_large_run_active active_{};
  nalloc_large_run_active seed_{};
  nalloc_owner_token owner_{nalloc_owner_token_make(1U)};
  std::array<std::uintptr_t, 8U> addresses_{};
  std::uintptr_t setup_address_{};
  std::size_t size_{};
  std::size_t batch_{};
  std::uint32_t pages_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(LargeRunRuntimeFixture, prepared_variable_run_batch)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("large variable-run setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    active_ = seed_;
    for (std::size_t index = 0U; index < batch_; ++index) {
      const bool allocated = nalloc_large_run_allocate_prepared_unchecked(
          &runtime_, &active_, pages_, size_, layout_.page_size,
          &addresses_[index]);
      benchmark::DoNotOptimize(addresses_[index]);
      if (!allocated) {
        state.SkipWithError("prepared variable-run batch exhausted early");
        break;
      }
    }
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(batch_));
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(batch_ * size_));
}

BENCHMARK_REGISTER_F(LargeRunRuntimeFixture, prepared_variable_run_batch)
    ->Arg(257)
    ->Arg(512)
    ->Arg(1024);

} // namespace
