#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <benchmark/benchmark.h>

#include "nalloc/internal/large_runtime.h"

namespace {

class LargeRuntimeFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    pages_ = static_cast<std::uint32_t>(state.range(0));
    if (backend_ == nullptr || pages_ == 0U ||
        pages_ > NALLOC_SLAB_CURSOR_SLOT_COUNT_MAX ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_large_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_LARGE_POOL_BOOTSTRAP_READY ||
        !nalloc_large_active_initialize(&active_)) {
      return;
    }
    runtime_ = {&layout_, &pool_, backend_};
    size_ = static_cast<std::size_t>(pages_) * layout_.page_size - 1U;
    ready_ = nalloc_large_runtime_is_canonical(&runtime_) &&
             nalloc_large_allocate_transition(
                 &runtime_, owner_, &active_, NALLOC_LARGE_CONTAINER_MIN_BYTES,
                 NALLOC_LARGE_BACKING_PREFER_HUGE, pages_, size_,
                 layout_.page_size, &setup_address_)
                     .outcome == NALLOC_LARGE_OK;
    seed_ = active_;
    batch_ = static_cast<std::size_t>(active_.cursor.available_slots / pages_);
    if (batch_ > addresses_.size()) {
      batch_ = addresses_.size();
    }
    ready_ = ready_ && batch_ != 0U;
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      benchmark::DoNotOptimize(
          nalloc_large_try_deallocate(&runtime_, owner_, setup_address_));
      for (std::size_t index = 0U; index < batch_; ++index) {
        benchmark::DoNotOptimize(
            nalloc_large_try_deallocate(&runtime_, owner_, addresses_[index]));
      }
      bool has_live = false;
      benchmark::DoNotOptimize(
          nalloc_large_reconcile_owner(&runtime_, owner_, &active_, &has_live));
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
  nalloc_large_active active_{};
  nalloc_large_active seed_{};
  nalloc_owner_token owner_{nalloc_owner_token_make(1U)};
  std::array<std::uintptr_t, 8U> addresses_{};
  std::uintptr_t setup_address_{};
  std::size_t size_{};
  std::size_t batch_{};
  std::uint32_t pages_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(LargeRuntimeFixture, active_slot_batch)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("large variable-run setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    active_ = seed_;
    for (std::size_t index = 0U; index < batch_; ++index) {
      const bool allocated =
          nalloc_large_allocate_active(&runtime_, &active_, pages_, size_,
                                       layout_.page_size, &addresses_[index]);
      benchmark::DoNotOptimize(addresses_[index]);
      if (!allocated) {
        state.SkipWithError("active slot batch exhausted early");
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

BENCHMARK_REGISTER_F(LargeRuntimeFixture, active_slot_batch)
    ->Arg(257)
    ->Arg(512)
    ->Arg(1024);

static void BM_LargeRuntimeReturnedRangeTransition(benchmark::State &state) {
  const nalloc_vm_backend *const backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  nalloc_large_pool pool{};
  nalloc_large_active active{};
  constexpr nalloc_owner_token owner{1U};
  if (backend == nullptr ||
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout) !=
          NALLOC_VM_OK ||
      nalloc_large_pool_bootstrap(backend, &layout, &pool).outcome !=
          NALLOC_LARGE_POOL_BOOTSTRAP_READY ||
      !nalloc_large_active_initialize(&active)) {
    state.SkipWithError("returned-range runtime setup failed");
    return;
  }
  const nalloc_large_runtime runtime{&layout, &pool, backend};
  constexpr std::uint32_t pages = 64U;
  constexpr std::size_t target_bytes = std::size_t{1U} << 20U;
  const std::size_t size =
      static_cast<std::size_t>(pages) * layout.page_size - 1U;
  std::array<std::uintptr_t, 4U> addresses{};

  auto allocate = [&](std::uint32_t request_pages,
                      std::uintptr_t *address) -> bool {
    const std::size_t request_size =
        static_cast<std::size_t>(request_pages) * layout.page_size - 1U;
    return nalloc_large_allocate_active(&runtime, &active, request_pages,
                                        request_size, layout.page_size,
                                        address) ||
           nalloc_large_allocate_transition(
               &runtime, owner, &active, target_bytes,
               NALLOC_LARGE_BACKING_PREFER_HUGE, request_pages, request_size,
               layout.page_size, address)
                   .outcome == NALLOC_LARGE_OK;
  };

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    bool setup = true;
    for (std::uintptr_t &address : addresses) {
      setup = allocate(pages, &address) && setup;
    }
    setup =
        setup &&
        nalloc_large_try_deallocate(&runtime, owner, addresses[1]).outcome ==
            NALLOC_LARGE_OK;
    state.ResumeTiming();

    std::uintptr_t reused = 0U;
    const bool allocated = allocate(pages, &reused);
    benchmark::DoNotOptimize(reused);
    benchmark::ClobberMemory();

    state.PauseTiming();
    bool cleaned = allocated && reused == addresses[1];
    for (std::size_t index : {0U, 2U, 3U}) {
      cleaned = nalloc_large_try_deallocate(&runtime, owner, addresses[index])
                        .outcome == NALLOC_LARGE_OK &&
                cleaned;
    }
    cleaned = nalloc_large_try_deallocate(&runtime, owner, reused).outcome ==
                  NALLOC_LARGE_OK &&
              cleaned;
    bool has_live = true;
    cleaned = nalloc_large_reconcile_owner(&runtime, owner, &active, &has_live)
                      .outcome == NALLOC_LARGE_OK &&
              !has_live && cleaned;
    if (!setup || !cleaned) {
      state.SkipWithError("returned-range transition lifecycle failed");
    }
    state.ResumeTiming();
    if (!setup || !cleaned) {
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(size));

  if (nalloc_large_pool_has_reservation(&pool)) {
    benchmark::DoNotOptimize(nalloc_large_pool_release(backend, &pool));
  }
  if (nalloc_geometry_layout_has_reservations(&layout)) {
    benchmark::DoNotOptimize(nalloc_geometry_layout_release(backend, &layout));
  }
}

BENCHMARK(BM_LargeRuntimeReturnedRangeTransition);

static void BM_LargeRuntimeReconcileOwner(benchmark::State &state) {
  const nalloc_vm_backend *const backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  nalloc_large_pool pool{};
  nalloc_large_active active{};
  constexpr nalloc_owner_token owner{1U};
  constexpr std::uint32_t container_pages = 64U;
  if (backend == nullptr || state.range(0) < 0 ||
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout) !=
          NALLOC_VM_OK ||
      nalloc_large_pool_bootstrap(backend, &layout, &pool).outcome !=
          NALLOC_LARGE_POOL_BOOTSTRAP_READY ||
      !nalloc_large_active_initialize(&active)) {
    state.SkipWithError("owner reconciliation setup failed");
    return;
  }
  const nalloc_large_runtime runtime{&layout, &pool, backend};
  const std::size_t target_bytes =
      static_cast<std::size_t>(container_pages) * layout.page_size;
  const std::size_t size = target_bytes - 1U;
  const std::size_t container_count = static_cast<std::size_t>(state.range(0));
  std::vector<std::uintptr_t> addresses(container_count, 0U);
  bool ready = true;
  for (std::uintptr_t &address : addresses) {
    ready = ready && nalloc_large_allocate_transition(
                         &runtime, owner, &active, target_bytes,
                         NALLOC_LARGE_BACKING_PREFER_HUGE, container_pages,
                         size, layout.page_size, &address)
                             .outcome == NALLOC_LARGE_OK;
  }
  bool has_live = false;
  ready = ready &&
          nalloc_large_reconcile_owner(&runtime, owner, &active, &has_live)
                  .outcome == NALLOC_LARGE_OK &&
          has_live == (container_count != 0U);
  if (!ready) {
    state.SkipWithError("owner reconciliation preparation failed");
  }

  if (ready) {
    for (auto iteration : state) {
      static_cast<void>(iteration);
      const nalloc_large_result reconciled =
          nalloc_large_reconcile_owner(&runtime, owner, &active, &has_live);
      benchmark::DoNotOptimize(has_live);
      if (reconciled.outcome != NALLOC_LARGE_OK ||
          has_live != (container_count != 0U)) {
        state.SkipWithError("owner reconciliation failed");
        break;
      }
    }
  }
  state.counters["containers"] = static_cast<double>(container_count);
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(container_count));

  for (const std::uintptr_t address : addresses) {
    benchmark::DoNotOptimize(
        nalloc_large_try_deallocate(&runtime, owner, address));
  }
  benchmark::DoNotOptimize(
      nalloc_large_reconcile_owner(&runtime, owner, &active, &has_live));
  if (nalloc_large_pool_has_reservation(&pool)) {
    benchmark::DoNotOptimize(nalloc_large_pool_release(backend, &pool));
  }
  if (nalloc_geometry_layout_has_reservations(&layout)) {
    benchmark::DoNotOptimize(nalloc_geometry_layout_release(backend, &layout));
  }
}

BENCHMARK(BM_LargeRuntimeReconcileOwner)->Arg(0)->Arg(1)->Arg(32)->Arg(256);

static void BM_LargeRuntimeReconcileAbandonedNoOwned(benchmark::State &state) {
  const nalloc_vm_backend *const backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  nalloc_large_pool pool{};
  constexpr nalloc_owner_token owner{1U};
  if (backend == nullptr ||
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout) !=
          NALLOC_VM_OK ||
      nalloc_large_pool_bootstrap(backend, &layout, &pool).outcome !=
          NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
    state.SkipWithError("abandoned reconciliation setup failed");
    return;
  }
  const nalloc_large_runtime runtime{&layout, &pool, backend};
  bool has_live = true;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const nalloc_large_result reconciled =
        nalloc_large_reconcile_abandoned(&runtime, owner, &has_live);
    benchmark::DoNotOptimize(has_live);
    if (reconciled.outcome != NALLOC_LARGE_OK || has_live) {
      state.SkipWithError("abandoned reconciliation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  if (nalloc_large_pool_has_reservation(&pool)) {
    benchmark::DoNotOptimize(nalloc_large_pool_release(backend, &pool));
  }
  if (nalloc_geometry_layout_has_reservations(&layout)) {
    benchmark::DoNotOptimize(nalloc_geometry_layout_release(backend, &layout));
  }
}

BENCHMARK(BM_LargeRuntimeReconcileAbandonedNoOwned);

static void BM_LargeRuntimeReclaimExtent(benchmark::State &state) {
  const nalloc_vm_backend *const backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  nalloc_large_pool pool{};
  nalloc_large_active active{};
  constexpr nalloc_owner_token owner{1U};
  if (backend == nullptr ||
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout) !=
          NALLOC_VM_OK ||
      nalloc_large_pool_bootstrap(backend, &layout, &pool).outcome !=
          NALLOC_LARGE_POOL_BOOTSTRAP_READY ||
      !nalloc_large_active_initialize(&active)) {
    state.SkipWithError("large reclaim setup failed");
    return;
  }
  const nalloc_large_runtime runtime{&layout, &pool, backend};
  const std::size_t target_bytes =
      static_cast<std::size_t>(state.range(0)) * layout.page_size;
  const std::size_t size = layout.page_size - 1U;

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    std::uintptr_t address = 0U;
    const bool allocated =
        nalloc_large_allocate_transition(&runtime, owner, &active, target_bytes,
                                         NALLOC_LARGE_BACKING_PREFER_HUGE, 1U,
                                         size, layout.page_size, &address)
            .outcome == NALLOC_LARGE_OK;
    const nalloc_page_id container =
        allocated ? nalloc_slab_ref_page(active.container)
                  : nalloc_page_id_invalid();
    bool has_live = true;
    const bool retired =
        allocated &&
        nalloc_large_try_deallocate(&runtime, owner, address).outcome ==
            NALLOC_LARGE_OK &&
        nalloc_large_reconcile_owner(&runtime, owner, &active, &has_live)
                .outcome == NALLOC_LARGE_OK &&
        !has_live;
    state.ResumeTiming();

    std::uint32_t reclaimed_pages = 0U;
    const nalloc_large_result reclaimed =
        retired
            ? nalloc_large_reclaim_extent(
                  &runtime, container,
                  static_cast<std::uint32_t>(state.range(0)), &reclaimed_pages)
            : nalloc_large_result{NALLOC_LARGE_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT};
    nalloc_large_outcome outcome = reclaimed.outcome;
    benchmark::DoNotOptimize(outcome);
    benchmark::DoNotOptimize(reclaimed_pages);
    benchmark::ClobberMemory();
    if (reclaimed.outcome != NALLOC_LARGE_OK) {
      state.SkipWithError("large reclaim lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(target_bytes));

  if (nalloc_large_pool_has_reservation(&pool)) {
    benchmark::DoNotOptimize(nalloc_large_pool_release(backend, &pool));
  }
  if (nalloc_geometry_layout_has_reservations(&layout)) {
    benchmark::DoNotOptimize(nalloc_geometry_layout_release(backend, &layout));
  }
}

BENCHMARK(BM_LargeRuntimeReclaimExtent)->Arg(64)->Arg(256)->Arg(4096);

static void BM_LargeRuntimeReclaimOwnerEmpty(benchmark::State &state) {
  const nalloc_vm_backend *const backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  nalloc_large_pool pool{};
  nalloc_large_active current{};
  constexpr nalloc_owner_token owner{1U};
  if (backend == nullptr ||
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout) !=
          NALLOC_VM_OK ||
      nalloc_large_pool_bootstrap(backend, &layout, &pool).outcome !=
          NALLOC_LARGE_POOL_BOOTSTRAP_READY ||
      !nalloc_large_active_initialize(&current)) {
    state.SkipWithError("owner-empty reclaim setup failed");
    return;
  }
  const nalloc_large_runtime runtime{&layout, &pool, backend};
  constexpr std::uint32_t pages = NALLOC_CHUNK_PAGES;
  constexpr std::size_t bytes = NALLOC_MEDIUM_CONTAINER_MIN_BYTES;

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    std::uintptr_t sparse = 0U;
    std::uintptr_t dense = 0U;
    const bool prepared =
        nalloc_large_allocate_transition(&runtime, owner, &current, bytes,
                                         NALLOC_LARGE_BACKING_DEFAULT, pages,
                                         bytes, layout.page_size, &sparse)
                .outcome == NALLOC_LARGE_OK &&
        nalloc_large_allocate_transition(&runtime, owner, &current, bytes,
                                         NALLOC_LARGE_BACKING_PREFER_HUGE,
                                         pages, bytes, layout.page_size, &dense)
                .outcome == NALLOC_LARGE_OK &&
        nalloc_large_try_deallocate(&runtime, owner, sparse).outcome ==
            NALLOC_LARGE_OK &&
        nalloc_large_try_deallocate(&runtime, owner, dense).outcome ==
            NALLOC_LARGE_OK;
    state.ResumeTiming();

    std::uint32_t reclaimed_pages = 0U;
    const nalloc_large_result reclaimed =
        prepared
            ? nalloc_large_reclaim_owner_empty_containers(
                  &runtime, owner, &current, NALLOC_LARGE_CANDIDATE_SCAN_BUDGET,
                  4096U, true, &reclaimed_pages)
            : nalloc_large_result{NALLOC_LARGE_INVALID,
                                  NALLOC_VM_INVALID_ARGUMENT};
    nalloc_large_outcome outcome = reclaimed.outcome;
    benchmark::DoNotOptimize(outcome);
    benchmark::DoNotOptimize(reclaimed_pages);
    benchmark::ClobberMemory();

    state.PauseTiming();
    if (reclaimed.outcome != NALLOC_LARGE_OK ||
        reclaimed_pages != NALLOC_CHUNK_PAGES) {
      state.SkipWithError("owner-empty reclaim lifecycle failed");
    }
    state.ResumeTiming();
    if (reclaimed.outcome != NALLOC_LARGE_OK ||
        reclaimed_pages != NALLOC_CHUNK_PAGES) {
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * 2);
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(bytes));

  bool has_live = true;
  benchmark::DoNotOptimize(
      nalloc_large_reconcile_owner(&runtime, owner, &current, &has_live));
  if (nalloc_large_pool_has_reservation(&pool)) {
    benchmark::DoNotOptimize(nalloc_large_pool_release(backend, &pool));
  }
  if (nalloc_geometry_layout_has_reservations(&layout)) {
    benchmark::DoNotOptimize(nalloc_geometry_layout_release(backend, &layout));
  }
}

BENCHMARK(BM_LargeRuntimeReclaimOwnerEmpty);

} // namespace
