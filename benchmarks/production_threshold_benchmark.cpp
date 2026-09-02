#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "experiments/vm/discard_model.h"
#include "nalloc/internal/allocation_runtime.h"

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

struct SelectedSlot {
  std::uintptr_t begin{};
  std::size_t pages{};
};

class ThresholdRuntimeFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    range_count_ = 0U;
    slot_count_ = 0U;
    ready_ = false;
    owner_ = {};
    node_pool_ = {};
    extent_pool_ = {};
    layout_ = {};
    backend_ = nalloc_vm_platform_backend();
    const auto policy_id = static_cast<nalloc_allocation_policy_id>(
        static_cast<std::uint8_t>(state.range(0)));
    policy_ = nalloc_allocation_policy_try_record(policy_id);
    if (backend_ == nullptr || policy_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_node_pool_bootstrap(
            backend_, &layout_,
            {0U, 1U, 0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX}, &node_pool_)
                .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY ||
        nalloc_extent_pool_bootstrap(backend_, &layout_, &extent_pool_)
                .outcome != NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const std::uint16_t slots = nalloc_size_class_slot_count(
          nalloc_size_class_record_for(nalloc_class_id_make(value)));
      density_[value] = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U),
                         false, 0U};
    }
    nalloc_node_pool_components node{};
    if (!nalloc_node_pool_resolve(&node_pool_, &layout_, &node)) {
      return;
    }
    small_runtime_ = {&layout_,
                      &node_pool_,
                      node.maintenance,
                      backend_,
                      density_.data(),
                      &page_slots_,
                      1U,
                      0U};
    page_slots_ = {&layout_, &extent_pool_, backend_};
    allocation_runtime_ = {&small_runtime_, &page_slots_, policy_};
    ready_ = nalloc_thread_initialize(&owner_) &&
             nalloc_thread_register(&small_runtime_, 0U, &owner_).outcome ==
                 NALLOC_SMALL_OK &&
             nalloc_allocation_runtime_is_canonical(&allocation_runtime_);
  }

  void TearDown(const benchmark::State &) override {
    if (owner_.state == NALLOC_THREAD_REGISTERED) {
      benchmark::DoNotOptimize(nalloc_thread_close(&small_runtime_, &owner_));
    }
    if (nalloc_extent_pool_has_reservation(&extent_pool_)) {
      benchmark::DoNotOptimize(
          nalloc_extent_pool_release(backend_, &extent_pool_));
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
        nalloc_allocation_policy_route(policy_, bytes, layout_.page_size);
    std::uintptr_t address = 0U;
    const nalloc_allocation_result allocated =
        nalloc_allocation_allocate_route(&allocation_runtime_, &owner_, route,
                                         bytes, layout_.page_size, &address);
    if (allocated.outcome != NALLOC_DISPATCH_OK) {
      return false;
    }
    *allocation = {address, bytes, route.regime};
    return true;
  }

  bool deallocate(const Allocation &allocation) {
    return nalloc_allocation_deallocate(&allocation_runtime_, &owner_,
                                        allocation.address)
               .outcome == NALLOC_DISPATCH_OK;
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
    record_slot(allocation);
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
    for (std::size_t index = 0U; index < slot_count_; ++index) {
      selected_pages += slots_[index].pages;
    }
    state.counters["resident_pages"] = static_cast<double>(resident_pages);
    state.counters["selected_slot_pages"] = static_cast<double>(selected_pages);
    state.counters["resident_over_peak"] =
        benchmark::Counter(static_cast<double>(resident_pages) /
                               static_cast<double>(peak_live_pages),
                           benchmark::Counter::kDefaults);
  }

  const nalloc_vm_backend *backend_{};
  const nalloc_allocation_policy_record *policy_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool node_pool_{};
  nalloc_extent_pool extent_pool_{};
  std::array<nalloc_small_slab_density_policy, NALLOC_SIZE_CLASS_COUNT>
      density_{};
  nalloc_small_runtime small_runtime_{};
  nalloc_page_slot_runtime page_slots_{};
  nalloc_allocation_runtime allocation_runtime_{};
  nalloc_thread owner_{};
  std::array<AddressRange, maximum_observations> ranges_{};
  std::array<SelectedSlot, maximum_observations> slots_{};
  std::size_t range_count_{};
  std::size_t slot_count_{};
  bool ready_{};

private:
  void record_slot(const Allocation &allocation) {
    nalloc_page_id page = nalloc_page_id_invalid();
    if (!nalloc_geometry_try_page_id(&layout_.geometry, allocation.address,
                                     &page)) {
      return;
    }
    const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(page);
    const std::uintptr_t begin = nalloc_geometry_page_address(
        &layout_.geometry,
        nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT));
    std::size_t pages = NALLOC_CHUNK_PAGES;
    if (allocation.regime == NALLOC_ALLOCATION_LARGE) {
      nalloc_extent_class_id extent_class = nalloc_extent_class_id_invalid();
      if (!nalloc_extent_class_try_map(allocation.bytes, layout_.page_size,
                                       &extent_class)) {
        return;
      }
      pages = static_cast<std::size_t>(
                  nalloc_extent_class_record_for(extent_class)->stride_chunks) *
              NALLOC_CHUNK_PAGES;
    }
    for (std::size_t index = 0U; index < slot_count_; ++index) {
      if (slots_[index].begin == begin) {
        return;
      }
    }
    if (slot_count_ < slots_.size()) {
      slots_[slot_count_++] = {begin, pages};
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
