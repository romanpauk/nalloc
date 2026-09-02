#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/extent_retention.h"

namespace {

class ExtentRetentionFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_extent_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED) {
      return;
    }
    runtime_ = {&layout_, &pool_, backend_};
    ready_ = nalloc_page_slot_runtime_is_canonical(&runtime_);
  }

  void TearDown(const benchmark::State &) override {
    if (nalloc_extent_pool_has_reservation(&pool_)) {
      benchmark::DoNotOptimize(nalloc_extent_pool_release(backend_, &pool_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_extent_pool pool_{};
  nalloc_page_slot_runtime runtime_{};
  nalloc_owner_token owner_{nalloc_owner_token_make(1U)};
  bool ready_{};
};

BENCHMARK_DEFINE_F(ExtentRetentionFixture, metadata_scan)
(benchmark::State &state) {
  nalloc_extent_retention_cursor cursor{};
  const auto scan_limit = static_cast<std::uint16_t>(state.range(0));
  const nalloc_extent_retention_policy policy{
      NALLOC_EXTENT_RETENTION_PAGE_CAPACITY, scan_limit, 1U, 0U};
  if (!ready_ ||
      !nalloc_extent_retention_cursor_initialize(&runtime_, &cursor)) {
    state.SkipWithError("extent retention scan setup failed");
    return;
  }

  std::uint64_t scanned = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const nalloc_extent_retention_report report =
        nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
    nalloc_retention_outcome outcome = report.outcome;
    std::uint32_t scanned_extents = report.scanned_extents;
    benchmark::DoNotOptimize(outcome);
    benchmark::DoNotOptimize(scanned_extents);
    if (report.outcome != NALLOC_RETENTION_PARTIAL &&
        report.outcome != NALLOC_RETENTION_NO_WORK) {
      state.SkipWithError("extent retention scan failed");
      break;
    }
    scanned += report.scanned_extents;
  }
  state.SetItemsProcessed(static_cast<std::int64_t>(scanned));
}

BENCHMARK_REGISTER_F(ExtentRetentionFixture, metadata_scan)
    ->Arg(1)
    ->Arg(64)
    ->Arg(4096)
    ->Arg(UINT16_MAX);

BENCHMARK_DEFINE_F(ExtentRetentionFixture, observe_fresh_pool)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("extent retention observation setup failed");
    return;
  }
  nalloc_extent_pool_components pool{};
  if (!nalloc_extent_pool_resolve(&pool_, &pool)) {
    state.SkipWithError("extent retention pool resolution failed");
    return;
  }
  const std::uint16_t group_count = pool.group_count;

  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_extent_retention_observation observation{};
    bool observed = nalloc_extent_retention_observe(&runtime_, &observation);
    benchmark::DoNotOptimize(observed);
    benchmark::DoNotOptimize(observation);
    if (!observed) {
      state.SkipWithError("extent retention observation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * group_count);
}

BENCHMARK_REGISTER_F(ExtentRetentionFixture, observe_fresh_pool);

BENCHMARK_DEFINE_F(ExtentRetentionFixture, observe_one_retained_extent)
(benchmark::State &state) {
  constexpr std::uint32_t pages = 64U;
  const std::size_t target_bytes =
      static_cast<std::size_t>(pages) * layout_.page_size;
  const std::size_t size = layout_.page_size - 1U;
  nalloc_page_slot_cursor slab{};
  std::uintptr_t address = 0U;
  bool has_live = true;
  if (!ready_ || !nalloc_page_slot_cursor_initialize(&slab) ||
      nalloc_page_slot_transition(&runtime_, owner_, &slab, target_bytes,
                                  NALLOC_PAGE_BACKING_PREFER_HUGE, 1U, size,
                                  layout_.page_size, &address)
              .outcome != NALLOC_PAGE_SLOT_OK ||
      nalloc_page_slot_try_deallocate(&runtime_, owner_, address).outcome !=
          NALLOC_PAGE_SLOT_OK ||
      nalloc_page_slot_reconcile_owner(&runtime_, owner_, &slab, &has_live)
              .outcome != NALLOC_PAGE_SLOT_OK ||
      has_live) {
    state.SkipWithError("extent retention observation setup failed");
    return;
  }

  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_extent_retention_observation observation{};
    bool observed = nalloc_extent_retention_observe(&runtime_, &observation);
    benchmark::DoNotOptimize(observed);
    benchmark::DoNotOptimize(observation);
    if (!observed || observation.retained_pages != pages ||
        observation.protected_pages != 0U) {
      state.SkipWithError("extent retention observation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(ExtentRetentionFixture, observe_one_retained_extent);

BENCHMARK_DEFINE_F(ExtentRetentionFixture, scan_and_reclaim)
(benchmark::State &state) {
  const auto pages = static_cast<std::uint32_t>(state.range(0));
  const std::size_t target_bytes =
      static_cast<std::size_t>(pages) * layout_.page_size;
  const std::size_t size = layout_.page_size - 1U;
  const nalloc_extent_retention_policy policy{pages, UINT16_MAX, 8U, 0U};
  if (!ready_) {
    state.SkipWithError("extent retention reclaim setup failed");
    return;
  }

  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    nalloc_page_slot_cursor slab{};
    std::uintptr_t address = 0U;
    bool has_live = true;
    nalloc_extent_retention_cursor cursor{};
    const bool retired =
        nalloc_page_slot_cursor_initialize(&slab) &&
        nalloc_page_slot_transition(&runtime_, owner_, &slab, target_bytes,
                                    NALLOC_PAGE_BACKING_PREFER_HUGE, 1U, size,
                                    layout_.page_size, &address)
                .outcome == NALLOC_PAGE_SLOT_OK &&
        nalloc_page_slot_try_deallocate(&runtime_, owner_, address).outcome ==
            NALLOC_PAGE_SLOT_OK &&
        nalloc_page_slot_reconcile_owner(&runtime_, owner_, &slab, &has_live)
                .outcome == NALLOC_PAGE_SLOT_OK &&
        !has_live &&
        nalloc_extent_retention_cursor_initialize(&runtime_, &cursor);
    state.ResumeTiming();

    const nalloc_extent_retention_report report =
        retired ? nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor)
                : nalloc_extent_retention_report{
                      0U,
                      0U,
                      0U,
                      0U,
                      NALLOC_RETENTION_INVALID,
                      NALLOC_VM_INVALID_ARGUMENT,
                      0U,
                  };
    nalloc_retention_outcome outcome = report.outcome;
    std::uint32_t reclaimed_pages = report.reclaimed_pages;
    benchmark::DoNotOptimize(outcome);
    benchmark::DoNotOptimize(reclaimed_pages);
    if (report.outcome != NALLOC_RETENTION_OK ||
        report.reclaimed_pages != pages) {
      state.SkipWithError("extent retention reclaim failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(target_bytes));
}

BENCHMARK_REGISTER_F(ExtentRetentionFixture, scan_and_reclaim)
    ->Arg(64)
    ->Arg(512)
    ->Arg(4096);

} // namespace
