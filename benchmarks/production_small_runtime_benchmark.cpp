#include <array>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/small_runtime.h"

namespace {

class SmallRuntimeFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    size_class_ =
        nalloc_class_id_make(static_cast<std::uint8_t>(state.range(0)));
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_node_pool_bootstrap(
            backend_, &layout_,
            {0U, 1U, 0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX}, &pool_)
                .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const nalloc_class_id size_class = nalloc_class_id_make(value);
      const std::uint16_t slots = nalloc_size_class_slot_count(
          nalloc_size_class_record_for(size_class));
      density_[value] = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U),
                         false, 0U};
    }
    nalloc_node_pool_components node{};
    if (!nalloc_node_pool_resolve(&pool_, &layout_, &node)) {
      return;
    }
    runtime_ = {
        &layout_, &pool_, node.maintenance, backend_, density_.data(), nullptr,
        1U,       0U};
    std::uintptr_t address = 0U;
    size_ = nalloc_size_class_size(nalloc_size_class_record_for(size_class_));
    ready_ = nalloc_thread_initialize(&thread_) &&
             nalloc_thread_initialize(&peer_) &&
             nalloc_small_reaper_initialize(&reaper_) &&
             nalloc_thread_register(&runtime_, 0U, &thread_).outcome ==
                 NALLOC_SMALL_OK &&
             nalloc_thread_register(&runtime_, 1U, &peer_).outcome ==
                 NALLOC_SMALL_OK &&
             nalloc_small_allocate_class_transition(&runtime_, &thread_,
                                                    size_class_, &address)
                     .outcome == NALLOC_SMALL_OK;
    if (ready_) {
      nalloc_small_deallocate(&thread_, &layout_, address);
    }
  }

  void TearDown(const benchmark::State &) override {
    if (peer_.state == NALLOC_THREAD_REGISTERED) {
      benchmark::DoNotOptimize(nalloc_thread_close(&runtime_, &peer_));
    }
    if (thread_.state == NALLOC_THREAD_REGISTERED) {
      benchmark::DoNotOptimize(nalloc_thread_close(&runtime_, &thread_));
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
  std::array<nalloc_small_slab_density_policy, NALLOC_SIZE_CLASS_COUNT>
      density_{};
  nalloc_small_runtime runtime_{};
  nalloc_thread thread_{};
  nalloc_thread peer_{};
  nalloc_small_reaper reaper_{};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  std::size_t size_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(SmallRuntimeFixture, allocate_return)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("small-runtime setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    if (!nalloc_small_allocate(&thread_, &layout_, size_, &address)) {
      state.SkipWithError("small-runtime slab allocation failed");
      break;
    }
    benchmark::DoNotOptimize(address);
    nalloc_small_deallocate(&thread_, &layout_, address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallRuntimeFixture, allocate_return)
    ->Arg(0)
    ->Arg(3)
    ->Arg(15)
    ->Arg(27)
    ->Arg(31)
    ->Arg(35)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

BENCHMARK_DEFINE_F(SmallRuntimeFixture, allocate_return_routed)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("small-runtime setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    if (!nalloc_small_allocate(&thread_, &layout_, size_, &address)) {
      state.SkipWithError("small-runtime slab allocation failed");
      break;
    }
    benchmark::DoNotOptimize(address);
    nalloc_small_deallocate_routed(&thread_, &layout_, address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallRuntimeFixture, allocate_return_routed)
    ->Arg(0)
    ->Arg(3)
    ->Arg(15)
    ->Arg(27)
    ->Arg(31)
    ->Arg(35)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

BENCHMARK_DEFINE_F(SmallRuntimeFixture, remote_return_routed_contended)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("small-runtime setup failed");
    return;
  }
  std::uintptr_t address = 0U;
  if (!nalloc_small_allocate(&thread_, &layout_, size_, &address)) {
    state.SkipWithError("small-runtime slab allocation failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_small_deallocate_routed(&peer_, &layout_, address);
    benchmark::ClobberMemory();
  }
  nalloc_bitmap_drain_result drained{};
  benchmark::DoNotOptimize(nalloc_small_slab_try_drain_remote(
      &layout_, thread_.domain.arena.owner, size_class_,
      nalloc_small_slabs_page(&thread_.small, size_class_), &drained));
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallRuntimeFixture, remote_return_routed_contended)
    ->Arg(0)
    ->Arg(3)
    ->Arg(15)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

BENCHMARK_DEFINE_F(SmallRuntimeFixture, remote_drain_reuse_exhausted_slab)
(benchmark::State &state) {
  if (!ready_ || size_class_.value != NALLOC_SIZE_CLASS_COUNT - 1U) {
    state.SkipWithError("upper-small runtime setup failed");
    return;
  }
  const std::uint16_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class_));
  std::array<std::uintptr_t, NALLOC_BITMAP_MAX_SLOTS> objects{};
  for (std::uint16_t slot = 0U; slot < slot_count; ++slot) {
    if (!nalloc_small_allocate(&thread_, &layout_, size_, &objects[slot])) {
      state.SkipWithError("slab exhaustion setup failed");
      return;
    }
  }
  std::uintptr_t address = objects[0];
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_small_deallocate_routed(&peer_, &layout_, address);
    if (nalloc_small_allocate_class_transition(&runtime_, &thread_, size_class_,
                                               &address)
                .outcome != NALLOC_SMALL_OK ||
        address != objects[0]) {
      state.SkipWithError("remote drain failed");
      break;
    }
    benchmark::DoNotOptimize(address);
  }
  for (std::uint16_t slot = 0U; slot < slot_count; ++slot) {
    nalloc_small_deallocate(&thread_, &layout_, objects[slot]);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallRuntimeFixture, remote_drain_reuse_exhausted_slab)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

BENCHMARK_DEFINE_F(SmallRuntimeFixture, remote_drain_consume_slab)
(benchmark::State &state) {
  if (!ready_ || size_class_.value != NALLOC_SIZE_CLASS_COUNT - 1U) {
    state.SkipWithError("upper-small runtime setup failed");
    return;
  }
  const std::uint16_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class_));
  std::array<std::uintptr_t, NALLOC_BITMAP_MAX_SLOTS> objects{};
  for (std::uint16_t slot = 0U; slot < slot_count; ++slot) {
    if (!nalloc_small_allocate(&thread_, &layout_, size_, &objects[slot])) {
      state.SkipWithError("slab exhaustion setup failed");
      return;
    }
  }
  const nalloc_page_id anchor =
      nalloc_small_slabs_page(&thread_.small, size_class_);
  std::uintptr_t address = objects[0];
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_small_deallocate_routed(&peer_, &layout_, address);
    if (!nalloc_small_slab_allocate_remote_returned(&layout_, size_class_,
                                                    anchor, &address) ||
        address != objects[0]) {
      state.SkipWithError("slab remote consume failed");
      break;
    }
    benchmark::DoNotOptimize(address);
  }
  for (std::uint16_t slot = 0U; slot < slot_count; ++slot) {
    nalloc_small_deallocate(&thread_, &layout_, objects[slot]);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallRuntimeFixture, remote_drain_consume_slab)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

BENCHMARK_DEFINE_F(SmallRuntimeFixture, older_remote_poll_reuse_one_slot)
(benchmark::State &state) {
  if (!ready_ || size_class_.value != NALLOC_SIZE_CLASS_COUNT - 1U) {
    state.SkipWithError("older-slab polling setup failed");
    return;
  }
  std::uintptr_t objects[2] = {0U, 0U};
  if (!nalloc_small_allocate(&thread_, &layout_, size_, &objects[0]) ||
      nalloc_small_allocate_class_transition(&runtime_, &thread_, size_class_,
                                             &objects[1])
              .outcome != NALLOC_SMALL_OK) {
    state.SkipWithError("two-slab polling setup failed");
    return;
  }
  std::size_t target = 0U;
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_small_deallocate_routed(&peer_, &layout_, objects[target]);
    std::uintptr_t reused = 0U;
    if (nalloc_small_allocate_class_transition(&runtime_, &thread_, size_class_,
                                               &reused)
                .outcome != NALLOC_SMALL_OK ||
        reused != objects[target]) {
      state.SkipWithError("older remote slab was not reused");
      break;
    }
    benchmark::DoNotOptimize(reused);
    target ^= 1U;
  }
  nalloc_small_deallocate(&thread_, &layout_, objects[0]);
  nalloc_small_deallocate(&thread_, &layout_, objects[1]);
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallRuntimeFixture, older_remote_poll_reuse_one_slot)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

BENCHMARK_DEFINE_F(SmallRuntimeFixture, abandon_reclaim_empty_slab)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("small-runtime setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    if (nalloc_thread_abandon(&runtime_, &thread_).outcome != NALLOC_SMALL_OK ||
        nalloc_small_reaper_try_reclaim(&runtime_, &reaper_, 0U, 1U).outcome !=
            NALLOC_SMALL_OK ||
        nalloc_thread_register(&runtime_, 0U, &thread_).outcome !=
            NALLOC_SMALL_OK) {
      state.SkipWithError("empty abandoned slab lifecycle failed");
      break;
    }
    std::uintptr_t address = 0U;
    if (nalloc_small_allocate_class_transition(&runtime_, &thread_, size_class_,
                                               &address)
            .outcome != NALLOC_SMALL_OK) {
      state.SkipWithError("replacement slab creation failed");
      break;
    }
    nalloc_small_deallocate(&thread_, &layout_, address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallRuntimeFixture, abandon_reclaim_empty_slab)
    ->Arg(0)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

BENCHMARK_DEFINE_F(SmallRuntimeFixture,
                   abandon_live_then_remote_return_and_reclaim)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("small-runtime setup failed");
    return;
  }
  std::uintptr_t address = 0U;
  if (!nalloc_small_allocate(&thread_, &layout_, size_, &address)) {
    state.SkipWithError("live abandoned slab setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    if (nalloc_thread_abandon(&runtime_, &thread_).outcome != NALLOC_SMALL_OK ||
        nalloc_small_reaper_try_reclaim(&runtime_, &reaper_, 0U, 1U).outcome !=
            NALLOC_SMALL_NOT_EMPTY) {
      state.SkipWithError("live abandoned slab was not preserved");
      break;
    }
    nalloc_small_deallocate_routed(&peer_, &layout_, address);
    if (nalloc_small_reaper_try_reclaim(&runtime_, &reaper_, 0U, 1U).outcome !=
            NALLOC_SMALL_OK ||
        nalloc_thread_register(&runtime_, 0U, &thread_).outcome !=
            NALLOC_SMALL_OK ||
        nalloc_small_allocate_class_transition(&runtime_, &thread_, size_class_,
                                               &address)
                .outcome != NALLOC_SMALL_OK) {
      state.SkipWithError("final remote return reclamation failed");
      break;
    }
    benchmark::DoNotOptimize(address);
  }
  if (thread_.state == NALLOC_THREAD_REGISTERED && address != 0U) {
    nalloc_small_deallocate(&thread_, &layout_, address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallRuntimeFixture,
                     abandon_live_then_remote_return_and_reclaim)
    ->Arg(0)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

} // namespace
