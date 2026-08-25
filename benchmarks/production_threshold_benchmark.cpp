#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "experiments/vm/discard_model.h"
#include "nalloc/internal/allocation_policy.h"
#include "nalloc/internal/large_runtime.h"
#include "nalloc/internal/medium_runtime.h"
#include "nalloc/internal/small_runtime.h"

namespace {

constexpr std::array<std::uint16_t, 5> phase_pages{64U, 96U, 128U, 192U, 256U};
constexpr std::array<std::uint16_t, 4> churn_pages{96U, 128U, 192U, 256U};
constexpr std::size_t maximum_observations = 16U;

struct Allocation {
  std::uintptr_t address{};
  std::size_t bytes{};
  nalloc_allocation_regime regime{NALLOC_ALLOCATION_INVALID};
};

struct AddressRange {
  std::uintptr_t begin{};
  std::uintptr_t end{};
};

struct SelectedCell {
  std::uintptr_t begin{};
  std::size_t pages{};
};

class ThresholdRuntimeFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    range_count_ = 0U;
    cell_count_ = 0U;
    ready_ = false;
    owner_ = {};
    node_pool_ = {};
    large_pool_ = {};
    layout_ = {};
    backend_ = nalloc_vm_platform_backend();
    const auto policy_id = static_cast<nalloc_allocation_policy_id>(
        static_cast<std::uint8_t>(state.range(0)));
    policy_ = nalloc_allocation_policy_record_checked(policy_id);
    if (backend_ == nullptr || policy_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_node_pool_bootstrap(
            backend_, &layout_,
            {0U, 1U, 0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX}, &node_pool_)
                .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY ||
        nalloc_large_pool_bootstrap(backend_, &layout_, &large_pool_).outcome !=
            NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const std::uint16_t slots = nalloc_size_class_slot_count(
          nalloc_size_class_record_for(nalloc_class_id_make(value)));
      density_[value] = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U),
                         false, 0U};
    }
    small_runtime_ = {&layout_, &node_pool_, backend_, density_.data(), 1U, 0U};
    medium_runtime_ = {&layout_, &node_pool_, backend_, 1U, 0U};
    large_runtime_ = {&layout_, &large_pool_, backend_};
    ready_ =
        nalloc_small_thread_initialize(&owner_) &&
        nalloc_small_thread_register(&small_runtime_, 0U, &owner_).outcome ==
            NALLOC_SMALL_OK &&
        nalloc_medium_runtime_is_canonical(&medium_runtime_) &&
        nalloc_large_runtime_is_canonical(&large_runtime_);
  }

  void TearDown(const benchmark::State &) override {
    if (owner_.state == NALLOC_SMALL_THREAD_REGISTERED) {
      benchmark::DoNotOptimize(
          nalloc_medium_drain_returned(&medium_runtime_, &owner_.domain));
      benchmark::DoNotOptimize(
          nalloc_small_thread_close(&small_runtime_, &owner_));
    }
    if (nalloc_large_pool_has_reservation(&large_pool_)) {
      benchmark::DoNotOptimize(
          nalloc_large_pool_release(backend_, &large_pool_));
    }
    if (nalloc_node_pool_has_reservation(&node_pool_)) {
      benchmark::DoNotOptimize(nalloc_node_pool_release(backend_, &node_pool_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  bool allocate(std::uint16_t pages, Allocation *allocation) {
    if (allocation == nullptr) {
      return false;
    }
    const std::size_t bytes =
        static_cast<std::size_t>(pages) * layout_.page_size;
    const nalloc_allocation_route route =
        nalloc_allocation_policy_route_unchecked(policy_, bytes,
                                                 layout_.page_size);
    std::uintptr_t address = 0U;
    bool allocated = false;
    if (route.regime == NALLOC_ALLOCATION_MEDIUM) {
      allocated = nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U,
                                         0U, bytes, &address)
                      .outcome == NALLOC_MEDIUM_OK;
    } else if (route.regime == NALLOC_ALLOCATION_LARGE) {
      allocated = nalloc_large_allocate(
                      &large_runtime_, owner_.domain.arena.owner,
                      nalloc_large_group_id_make(0U), nalloc_extent_id_make(0U),
                      bytes, layout_.page_size, &address)
                      .outcome == NALLOC_LARGE_OK;
    }
    if (!allocated) {
      return false;
    }
    *allocation = {address, bytes, route.regime};
    return true;
  }

  bool deallocate(const Allocation &allocation) {
    if (allocation.regime == NALLOC_ALLOCATION_MEDIUM) {
      return nalloc_medium_deallocate(&medium_runtime_, &owner_.domain,
                                      allocation.address)
                 .outcome == NALLOC_MEDIUM_OK;
    }
    return allocation.regime == NALLOC_ALLOCATION_LARGE &&
           nalloc_large_deallocate(&large_runtime_, allocation.address)
                   .outcome == NALLOC_LARGE_OK;
  }

  void touch_and_record(const Allocation &allocation) {
    for (std::size_t offset = 0U; offset < allocation.bytes;
         offset += layout_.page_size) {
      // User-visible benchmark setup deliberately establishes payload RSS.
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      *reinterpret_cast<volatile std::uint8_t *>(allocation.address + offset) =
          UINT8_C(1);
    }
    if (range_count_ < ranges_.size()) {
      ranges_[range_count_++] = {allocation.address,
                                 allocation.address + allocation.bytes};
    }
    record_cell(allocation);
  }

  bool warm_one(std::uint16_t pages) {
    Allocation allocation;
    if (!allocate(pages, &allocation)) {
      return false;
    }
    touch_and_record(allocation);
    return deallocate(allocation);
  }

  void publish_footprint(benchmark::State &state, std::size_t peak_live_pages) {
    const std::size_t resident_pages = observe_resident_pages();
    std::size_t selected_pages = 0U;
    for (std::size_t index = 0U; index < cell_count_; ++index) {
      selected_pages += cells_[index].pages;
    }
    state.counters["resident_pages"] = static_cast<double>(resident_pages);
    state.counters["selected_cell_pages"] = static_cast<double>(selected_pages);
    state.counters["resident_over_peak"] =
        benchmark::Counter(static_cast<double>(resident_pages) /
                               static_cast<double>(peak_live_pages),
                           benchmark::Counter::kDefaults);
  }

  const nalloc_vm_backend *backend_{};
  const nalloc_allocation_policy_record *policy_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool node_pool_{};
  nalloc_large_pool large_pool_{};
  std::array<nalloc_slab_density_policy, NALLOC_SIZE_CLASS_COUNT> density_{};
  nalloc_small_runtime small_runtime_{};
  nalloc_medium_runtime medium_runtime_{};
  nalloc_large_runtime large_runtime_{};
  nalloc_small_thread owner_{};
  std::array<AddressRange, maximum_observations> ranges_{};
  std::array<SelectedCell, maximum_observations> cells_{};
  std::size_t range_count_{};
  std::size_t cell_count_{};
  bool ready_{};

private:
  void record_cell(const Allocation &allocation) {
    nalloc_page_id page = nalloc_page_id_invalid();
    if (!nalloc_geometry_page_id_checked(&layout_.geometry, allocation.address,
                                         &page)) {
      return;
    }
    const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(page);
    const std::uintptr_t begin = nalloc_geometry_page_address_unchecked(
        &layout_.geometry,
        nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT));
    std::size_t pages = NALLOC_CHUNK_PAGES;
    if (allocation.regime == NALLOC_ALLOCATION_LARGE) {
      nalloc_large_zone_id zone = nalloc_large_zone_id_invalid();
      if (!nalloc_large_zone_map_checked(allocation.bytes, layout_.page_size,
                                         &zone)) {
        return;
      }
      pages = static_cast<std::size_t>(
                  nalloc_large_zone_record_for(zone)->stride_chunks) *
              NALLOC_CHUNK_PAGES;
    }
    for (std::size_t index = 0U; index < cell_count_; ++index) {
      if (cells_[index].begin == begin) {
        return;
      }
    }
    if (cell_count_ < cells_.size()) {
      cells_[cell_count_++] = {begin, pages};
    }
  }

  std::size_t observe_resident_pages() {
    std::sort(ranges_.begin(), ranges_.begin() + range_count_,
              [](const AddressRange &left, const AddressRange &right) {
                return left.begin < right.begin;
              });
    std::size_t resident = 0U;
    std::size_t index = 0U;
    while (index < range_count_) {
      AddressRange merged = ranges_[index++];
      while (index < range_count_ && ranges_[index].begin <= merged.end) {
        merged.end = std::max(merged.end, ranges_[index].end);
        ++index;
      }
      const std::size_t bytes =
          static_cast<std::size_t>(merged.end - merged.begin);
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      nalloc_discard_region region{reinterpret_cast<void *>(merged.begin),
                                   bytes,
                                   layout_.page_size,
                                   nullptr,
                                   0U,
                                   false};
      nalloc_mapping_observation observation{};
      if (!nalloc_discard_region_observe(&region, &observation)) {
        return 0U;
      }
      resident += observation.resident_pages;
    }
    return resident;
  }
};

BENCHMARK_DEFINE_F(ThresholdRuntimeFixture, phase_change_reuse)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("threshold-runtime setup failed");
    return;
  }
  bool warmed = true;
  for (const std::uint16_t pages : phase_pages) {
    warmed = warmed && warm_one(pages);
  }
  if (!warmed) {
    state.SkipWithError("phase-change warmup failed");
    return;
  }
  std::size_t next = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    Allocation allocation;
    const bool allocated = allocate(phase_pages[next], &allocation);
    const bool freed = allocated && deallocate(allocation);
    benchmark::DoNotOptimize(allocation.address);
    if (!freed) {
      state.SkipWithError("phase-change lifecycle failed");
      break;
    }
    next = (next + 1U) % phase_pages.size();
  }
  publish_footprint(state, phase_pages.back());
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(ThresholdRuntimeFixture, phase_change_reuse)
    ->Arg(NALLOC_ALLOCATION_POLICY_MEDIUM_256K)
    ->Arg(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);

BENCHMARK_DEFINE_F(ThresholdRuntimeFixture, sparse_survivor_churn)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("threshold-runtime setup failed");
    return;
  }
  Allocation survivor;
  bool warmed = allocate(phase_pages.front(), &survivor);
  if (warmed) {
    touch_and_record(survivor);
  }
  for (const std::uint16_t pages : churn_pages) {
    warmed = warmed && warm_one(pages);
  }
  if (!warmed) {
    if (survivor.address != 0U) {
      benchmark::DoNotOptimize(deallocate(survivor));
    }
    state.SkipWithError("sparse-survivor warmup failed");
    return;
  }
  std::size_t next = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    Allocation allocation;
    const bool allocated = allocate(churn_pages[next], &allocation);
    const bool freed = allocated && deallocate(allocation);
    benchmark::DoNotOptimize(allocation.address);
    if (!freed) {
      state.SkipWithError("sparse-survivor lifecycle failed");
      break;
    }
    next = (next + 1U) % churn_pages.size();
  }
  const bool survivor_freed = deallocate(survivor);
  publish_footprint(state, phase_pages.front() + churn_pages.back());
  if (!survivor_freed) {
    state.SkipWithError("sparse survivor free failed");
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(ThresholdRuntimeFixture, sparse_survivor_churn)
    ->Arg(NALLOC_ALLOCATION_POLICY_MEDIUM_256K)
    ->Arg(NALLOC_ALLOCATION_POLICY_MEDIUM_1M);

} // namespace
