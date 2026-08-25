#include <array>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/medium_runtime.h"
#include "nalloc/internal/small_runtime.h"

namespace {

class MediumRuntimeFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    pages_ = static_cast<std::uint16_t>(state.range(0));
    if (backend_ == nullptr || pages_ < NALLOC_RUN_HEAD_MIN_PAGES ||
        pages_ > NALLOC_CHUNK_PAGES ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_node_pool_bootstrap(
            backend_, &layout_,
            {0U, 1U, 0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX}, &pool_)
                .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const std::uint16_t slots = nalloc_size_class_slot_count(
          nalloc_size_class_record_for(nalloc_class_id_make(value)));
      density_[value] = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U),
                         false, 0U};
    }
    small_runtime_ = {&layout_, &pool_, backend_, density_.data(), 1U, 0U};
    medium_runtime_ = {&layout_, &pool_, backend_, 1U, 0U};
    size_ = static_cast<std::size_t>(pages_) * layout_.page_size;
    ready_ =
        nalloc_small_thread_initialize(&owner_) &&
        nalloc_small_thread_initialize(&peer_) &&
        nalloc_small_reaper_initialize(&reaper_) &&
        nalloc_small_thread_register(&small_runtime_, 0U, &owner_).outcome ==
            NALLOC_SMALL_OK &&
        nalloc_small_thread_register(&small_runtime_, 1U, &peer_).outcome ==
            NALLOC_SMALL_OK;
  }

  void TearDown(const benchmark::State &) override {
    if (peer_.state == NALLOC_SMALL_THREAD_REGISTERED) {
      benchmark::DoNotOptimize(
          nalloc_small_thread_close(&small_runtime_, &peer_));
    }
    if (owner_.state == NALLOC_SMALL_THREAD_REGISTERED) {
      benchmark::DoNotOptimize(
          nalloc_medium_drain_returned(&medium_runtime_, &owner_.domain));
      benchmark::DoNotOptimize(
          nalloc_small_thread_close(&small_runtime_, &owner_));
    }
    if (nalloc_node_pool_has_reservation(&pool_)) {
      benchmark::DoNotOptimize(nalloc_node_pool_release(backend_, &pool_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  std::array<nalloc_slab_density_policy, NALLOC_SIZE_CLASS_COUNT> density_{};
  nalloc_small_runtime small_runtime_{};
  nalloc_medium_runtime medium_runtime_{};
  nalloc_small_thread owner_{};
  nalloc_small_thread peer_{};
  nalloc_small_reaper reaper_{};
  std::size_t size_{};
  std::uint16_t pages_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(MediumRuntimeFixture, allocate_local_free)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("medium-runtime setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    const nalloc_medium_result allocated = nalloc_medium_allocate(
        &medium_runtime_, &owner_.domain, 0U, 0U, size_, &address);
    benchmark::DoNotOptimize(address);
    const nalloc_medium_result freed =
        nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address);
    if (allocated.outcome != NALLOC_MEDIUM_OK ||
        freed.outcome != NALLOC_MEDIUM_OK) {
      state.SkipWithError("medium local lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(MediumRuntimeFixture, allocate_local_free)
    ->Arg(2)
    ->Arg(4)
    ->Arg(8)
    ->Arg(9)
    ->Arg(32)
    ->Arg(64)
    ->Arg(256)
    ->Arg(512);

BENCHMARK_DEFINE_F(MediumRuntimeFixture, remote_free_drain_reuse)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("medium-runtime setup failed");
    return;
  }
  std::uintptr_t address = 0U;
  if (nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U, 0U, size_,
                             &address)
          .outcome != NALLOC_MEDIUM_OK) {
    state.SkipWithError("initial medium allocation failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const nalloc_medium_result returned =
        nalloc_medium_deallocate(&medium_runtime_, &peer_.domain, address);
    const nalloc_medium_result drained =
        nalloc_medium_drain_returned(&medium_runtime_, &owner_.domain);
    const nalloc_medium_result allocated = nalloc_medium_allocate(
        &medium_runtime_, &owner_.domain, 0U, 0U, size_, &address);
    benchmark::DoNotOptimize(address);
    if (returned.outcome != NALLOC_MEDIUM_OK ||
        drained.outcome != NALLOC_MEDIUM_OK || drained.reclaimed_count != 1U ||
        allocated.outcome != NALLOC_MEDIUM_OK) {
      state.SkipWithError("medium remote lifecycle failed");
      break;
    }
  }
  benchmark::DoNotOptimize(
      nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address));
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(MediumRuntimeFixture, remote_free_drain_reuse)
    ->Arg(2)
    ->Arg(4)
    ->Arg(8)
    ->Arg(9)
    ->Arg(32)
    ->Arg(64)
    ->Arg(256)
    ->Arg(512);

BENCHMARK_DEFINE_F(MediumRuntimeFixture, resize_grow_shrink_retained)
(benchmark::State &state) {
  const auto grown_pages = static_cast<std::uint16_t>(state.range(1));
  if (!ready_ || grown_pages <= pages_ || grown_pages > NALLOC_CHUNK_PAGES) {
    state.SkipWithError("medium resize setup failed");
    return;
  }
  std::uintptr_t address = 0U;
  const std::size_t grown_size =
      static_cast<std::size_t>(grown_pages) * layout_.page_size;
  if (nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U, 0U, size_,
                             &address)
              .outcome != NALLOC_MEDIUM_OK ||
      nalloc_medium_resize_in_place(&medium_runtime_, &owner_.domain, address,
                                    grown_size)
              .outcome != NALLOC_MEDIUM_OK ||
      nalloc_medium_resize_in_place(&medium_runtime_, &owner_.domain, address,
                                    size_)
              .outcome != NALLOC_MEDIUM_OK) {
    state.SkipWithError("medium resize warmup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const nalloc_medium_result grown = nalloc_medium_resize_in_place(
        &medium_runtime_, &owner_.domain, address, grown_size);
    const nalloc_medium_result shrunk = nalloc_medium_resize_in_place(
        &medium_runtime_, &owner_.domain, address, size_);
    benchmark::DoNotOptimize(address);
    if (grown.outcome != NALLOC_MEDIUM_OK ||
        shrunk.outcome != NALLOC_MEDIUM_OK) {
      state.SkipWithError("medium resize lifecycle failed");
      break;
    }
  }
  benchmark::DoNotOptimize(
      nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address));
  state.SetItemsProcessed(state.iterations() * 2);
}

BENCHMARK_REGISTER_F(MediumRuntimeFixture, resize_grow_shrink_retained)
    ->Args({9, 16})
    ->Args({9, 32})
    ->Args({64, 128})
    ->Args({128, 256});

BENCHMARK_DEFINE_F(MediumRuntimeFixture, abandon_live_remote_return_reclaim)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("medium-runtime setup failed");
    return;
  }
  std::uintptr_t address = 0U;
  if (nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U, 0U, size_,
                             &address)
          .outcome != NALLOC_MEDIUM_OK) {
    state.SkipWithError("initial medium allocation failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    if (nalloc_small_thread_abandon(&small_runtime_, &owner_).outcome !=
            NALLOC_SMALL_OK ||
        nalloc_small_reaper_try_reclaim(&small_runtime_, &reaper_, 0U, 1U)
                .outcome != NALLOC_SMALL_NOT_EMPTY ||
        nalloc_medium_deallocate(&medium_runtime_, &peer_.domain, address)
                .outcome != NALLOC_MEDIUM_OK ||
        nalloc_small_reaper_try_reclaim(&small_runtime_, &reaper_, 0U, 1U)
                .outcome != NALLOC_SMALL_OK ||
        nalloc_small_thread_register(&small_runtime_, 0U, &owner_).outcome !=
            NALLOC_SMALL_OK ||
        nalloc_medium_allocate(&medium_runtime_, &owner_.domain, 0U, 0U, size_,
                               &address)
                .outcome != NALLOC_MEDIUM_OK) {
      state.SkipWithError("abandoned medium lifecycle failed");
      break;
    }
    benchmark::DoNotOptimize(address);
  }
  if (owner_.state == NALLOC_SMALL_THREAD_REGISTERED && address != 0U) {
    benchmark::DoNotOptimize(
        nalloc_medium_deallocate(&medium_runtime_, &owner_.domain, address));
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(MediumRuntimeFixture, abandon_live_remote_return_reclaim)
    ->Arg(9)
    ->Arg(32)
    ->Arg(512);

} // namespace
