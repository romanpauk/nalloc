#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/allocation_runtime.h"
#include "nalloc/internal/allocation_statistics.h"

namespace {

class AllocationRuntimeFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    size_ = static_cast<std::size_t>(state.range(0));
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || size_ == 0U ||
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
      const auto *const record =
          nalloc_size_class_record_for(nalloc_class_id_make(value));
      density_[value] = {
          static_cast<std::uint16_t>(
              (nalloc_size_class_slot_count(record) * 3U + 3U) / 4U),
          false, 0U};
    }
    nalloc_node_pool_components node{};
    if (!nalloc_node_pool_resolve(&node_pool_, &layout_, &node)) {
      return;
    }
    small_ = {&layout_,
              &node_pool_,
              node.maintenance,
              backend_,
              density_.data(),
              &page_slots_,
              1U,
              0U};
    page_slots_ = {&layout_, &extent_pool_, backend_};
    runtime_ = {&small_, &page_slots_, nalloc_allocation_policy_default()};
    std::uintptr_t warm = 0U;
    ready_ =
        nalloc_thread_initialize(&thread_) &&
        nalloc_thread_register(&small_, 0U, &thread_).outcome ==
            NALLOC_SMALL_OK &&
        nalloc_allocation_runtime_is_canonical(&runtime_) &&
        nalloc_allocation_try_allocate(&runtime_, &thread_, size_, 16U, &warm)
                .outcome == NALLOC_DISPATCH_OK;
    if (ready_) {
      ready_ =
          nalloc_allocation_deallocate(&runtime_, &thread_, warm).outcome ==
          NALLOC_DISPATCH_OK;
    }
  }

  void TearDown(const benchmark::State &) override {
    if (thread_.state == NALLOC_THREAD_REGISTERED) {
      benchmark::DoNotOptimize(nalloc_thread_close(&small_, &thread_));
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
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool node_pool_{};
  nalloc_extent_pool extent_pool_{};
  std::array<nalloc_small_slab_density_policy, NALLOC_SIZE_CLASS_COUNT>
      density_{};
  nalloc_small_runtime small_{};
  nalloc_page_slot_runtime page_slots_{};
  nalloc_allocation_runtime runtime_{};
  nalloc_thread thread_{};
  std::size_t size_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, small_allocate_free)
(benchmark::State &state) {
  if (!ready_ || size_ > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    state.SkipWithError("allocation-runtime small setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    const nalloc_allocation_result allocated =
        nalloc_allocation_allocate(&runtime_, &thread_, size_, 16U, &address);
    benchmark::DoNotOptimize(address);
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate(&runtime_, &thread_, address);
    if (allocated.outcome != NALLOC_DISPATCH_OK ||
        freed.outcome != NALLOC_DISPATCH_OK) {
      state.SkipWithError("allocation-runtime small lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, small_allocate_free)
    ->Arg(16)
    ->Arg(64)
    ->Arg(1024)
    ->Arg(NALLOC_SIZE_CLASS_SMALL_LIMIT);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, medium_slots_allocate_free)
(benchmark::State &state) {
  if (!ready_ || size_ <= NALLOC_SIZE_CLASS_SMALL_LIMIT ||
      size_ > nalloc_allocation_policy_medium_limit(runtime_.policy)) {
    state.SkipWithError("allocation-runtime medium-slots setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    const nalloc_allocation_result allocated =
        nalloc_allocation_allocate(&runtime_, &thread_, size_, 16U, &address);
    benchmark::DoNotOptimize(address);
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate(&runtime_, &thread_, address);
    if (allocated.outcome != NALLOC_DISPATCH_OK ||
        freed.outcome != NALLOC_DISPATCH_OK) {
      state.SkipWithError("medium slots lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, medium_slots_allocate_free)
    ->Arg(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1)
    ->Arg((1 << 16) + 1)
    ->Arg((1 << 17) + 1)
    ->Arg((1 << 18) + 1)
    ->Arg((1 << 19) + 1)
    ->Arg((1 << 20) - 1);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, page_slots_slots_allocate_free)
(benchmark::State &state) {
  if (!ready_ ||
      size_ <= nalloc_allocation_policy_medium_limit(runtime_.policy)) {
    state.SkipWithError("allocation-runtime page-slots setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    const nalloc_allocation_result allocated =
        nalloc_allocation_allocate(&runtime_, &thread_, size_, 16U, &address);
    benchmark::DoNotOptimize(address);
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate(&runtime_, &thread_, address);
    if (allocated.outcome != NALLOC_DISPATCH_OK ||
        freed.outcome != NALLOC_DISPATCH_OK) {
      state.SkipWithError("page slots lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, page_slots_slots_allocate_free)
    ->Arg((1 << 20) + 1)
    ->Arg(2 << 20)
    ->Arg(4 << 20)
    ->Arg(16 << 20);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture,
                   page_slots_slots_batch_allocate_free)
(benchmark::State &state) {
  constexpr std::size_t batch_size = 16U;
  if (!ready_ ||
      size_ <= nalloc_allocation_policy_medium_limit(runtime_.policy)) {
    state.SkipWithError("allocation-runtime page-slots batch setup failed");
    return;
  }
  std::array<std::uintptr_t, batch_size> addresses{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::size_t allocated_count = 0U;
    for (; allocated_count < addresses.size(); ++allocated_count) {
      const nalloc_allocation_result allocated = nalloc_allocation_allocate(
          &runtime_, &thread_, size_, 16U, &addresses[allocated_count]);
      benchmark::DoNotOptimize(addresses[allocated_count]);
      if (allocated.outcome != NALLOC_DISPATCH_OK) {
        break;
      }
    }
    const bool allocated_all = allocated_count == addresses.size();
    bool freed_all = true;
    while (allocated_count != 0U) {
      --allocated_count;
      const nalloc_allocation_result freed = nalloc_allocation_deallocate(
          &runtime_, &thread_, addresses[allocated_count]);
      freed_all = freed_all && freed.outcome == NALLOC_DISPATCH_OK;
    }
    if (!allocated_all || !freed_all) {
      state.SkipWithError("page slots batch lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(batch_size));
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture,
                     page_slots_slots_batch_allocate_free)
    ->Arg((1 << 20) + 1);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, usable_size_metadata_only)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("allocation-runtime usable-size setup failed");
    return;
  }
  std::uintptr_t address = 0U;
  if (nalloc_allocation_try_allocate(&runtime_, &thread_, size_, 16U, &address)
          .outcome != NALLOC_DISPATCH_OK) {
    state.SkipWithError("allocation-runtime allocation failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::size_t usable = 0U;
    benchmark::DoNotOptimize(
        nalloc_allocation_try_usable_size(&runtime_, address, &usable));
    benchmark::DoNotOptimize(usable);
  }
  benchmark::DoNotOptimize(
      nalloc_allocation_deallocate(&runtime_, &thread_, address));
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, usable_size_metadata_only)
    ->Arg(64)
    ->Arg(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1)
    ->Arg((1 << 20) + 1);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, owner_statistics_snapshot)
(benchmark::State &state) {
  if (!ready_ ||
      size_ > nalloc_allocation_policy_medium_limit(runtime_.policy)) {
    state.SkipWithError("allocation owner-statistics setup failed");
    return;
  }
  nalloc_allocation_owner_statistics statistics{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const bool captured = nalloc_allocation_try_owner_statistics_snapshot(
        &runtime_, &thread_.domain, &statistics);
    benchmark::DoNotOptimize(statistics);
    if (!captured) {
      state.SkipWithError("allocation owner-statistics snapshot failed");
      break;
    }
  }
  state.counters["chunks"] = static_cast<double>(statistics.chunk_count);
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, owner_statistics_snapshot)
    ->Arg(64)
    ->Arg(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, owner_retention_direct_no_work)
(benchmark::State &state) {
  if (!ready_ || size_ > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    state.SkipWithError("direct owner-retention setup failed");
    return;
  }
  const nalloc_retention_policy policy{NALLOC_RETENTION_OWNER_PAGE_CAPACITY,
                                       NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 1U,
                                       NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U};
  nalloc_retention_result result{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    result = nalloc_retention_reclaim_owner(&policy, &thread_.domain.arena,
                                            runtime_.small->layout,
                                            runtime_.small->backend);
    benchmark::DoNotOptimize(result);
    if (result.outcome != NALLOC_RETENTION_NO_WORK) {
      state.SkipWithError("direct owner-retention scan failed");
      break;
    }
  }
  state.counters["chunks"] =
      static_cast<double>(thread_.domain.arena.chunk_count);
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, owner_retention_direct_no_work)
    ->Arg(64);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, owner_reclamation_no_work)
(benchmark::State &state) {
  if (!ready_ || size_ > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    state.SkipWithError("allocation owner-reclamation setup failed");
    return;
  }
  const nalloc_retention_policy policy{NALLOC_RETENTION_OWNER_PAGE_CAPACITY,
                                       NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 1U,
                                       NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U};
  nalloc_retention_result result{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    result = nalloc_allocation_try_reclaim_owner(&runtime_, &thread_, &policy);
    benchmark::DoNotOptimize(result);
    if (result.outcome != NALLOC_RETENTION_NO_WORK) {
      state.SkipWithError("allocation owner-reclamation scan failed");
      break;
    }
  }
  state.counters["chunks"] =
      static_cast<double>(thread_.domain.arena.chunk_count);
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, owner_reclamation_no_work)
    ->Arg(64);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, owner_maintenance_report)
(benchmark::State &state) {
  if (!ready_ || size_ > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    state.SkipWithError("owner-maintenance setup failed");
    return;
  }
  nalloc_retention_result retention{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    std::uint32_t generation = 0U;
    const nalloc_node_maintenance_status published =
        nalloc_node_maintenance_publish_report_request(
            small_.maintenance, NALLOC_RETENTION_OWNER_PAGE_CAPACITY,
            &generation);
    state.ResumeTiming();
    const nalloc_node_maintenance_status answered =
        nalloc_allocation_owner_maintenance(&runtime_, &thread_, &retention);
    benchmark::DoNotOptimize(retention);
    state.PauseTiming();
    const nalloc_node_maintenance_status completed =
        nalloc_node_maintenance_complete(small_.maintenance, generation);
    state.ResumeTiming();
    if (published != NALLOC_NODE_MAINTENANCE_READY ||
        answered != NALLOC_NODE_MAINTENANCE_READY ||
        completed != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("owner-maintenance report failed");
      break;
    }
  }
  state.counters["chunks"] =
      static_cast<double>(thread_.domain.arena.chunk_count);
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, owner_maintenance_report)
    ->Arg(64);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture,
                   owner_maintenance_retire_remote_empty)
(benchmark::State &state) {
  if (!ready_ || size_ > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    state.SkipWithError("owner-maintenance retirement setup failed");
    return;
  }
  const nalloc_owner_token peer = nalloc_owner_token_make(2U);
  nalloc_retention_result retention{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    std::uintptr_t address = 0U;
    const nalloc_allocation_result allocated = nalloc_allocation_try_allocate(
        &runtime_, &thread_, size_, 16U, &address);
    const bool returned =
        allocated.outcome == NALLOC_DISPATCH_OK &&
        nalloc_small_slab_try_return_remote(&layout_, peer, address);
    std::uint32_t generation = 0U;
    const nalloc_node_maintenance_status published =
        nalloc_node_maintenance_publish_report_request(
            small_.maintenance, NALLOC_RETENTION_OWNER_PAGE_CAPACITY,
            &generation);
    state.ResumeTiming();
    const nalloc_node_maintenance_status answered =
        nalloc_allocation_owner_maintenance(&runtime_, &thread_, &retention);
    benchmark::DoNotOptimize(retention);
    state.PauseTiming();
    const nalloc_node_maintenance_status completed =
        nalloc_node_maintenance_complete(small_.maintenance, generation);
    state.ResumeTiming();
    if (!returned || published != NALLOC_NODE_MAINTENANCE_READY ||
        answered != NALLOC_NODE_MAINTENANCE_READY ||
        completed != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("owner-maintenance retirement failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture,
                     owner_maintenance_retire_remote_empty)
    ->Arg(64);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, page_slots_statistics_snapshot)
(benchmark::State &state) {
  if (!ready_ ||
      size_ <= nalloc_allocation_policy_medium_limit(runtime_.policy)) {
    state.SkipWithError("allocation extent-statistics setup failed");
    return;
  }
  nalloc_allocation_extent_statistics statistics{};
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const bool captured = nalloc_allocation_try_extent_statistics_snapshot(
        &runtime_, &statistics);
    benchmark::DoNotOptimize(statistics);
    if (!captured) {
      state.SkipWithError("allocation extent-statistics snapshot failed");
      break;
    }
  }
  state.counters["extents"] = static_cast<double>(statistics.extent_capacity);
  state.counters["groups"] = static_cast<double>(statistics.group_count);
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, page_slots_statistics_snapshot)
    ->Arg((1 << 20) + 1);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, calloc_retained_lifecycle)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("allocation-runtime calloc setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    const nalloc_allocation_result allocated =
        nalloc_allocation_calloc(&runtime_, &thread_, 1U, size_, &address);
    benchmark::DoNotOptimize(address);
    benchmark::ClobberMemory();
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate(&runtime_, &thread_, address);
    if (allocated.outcome != NALLOC_DISPATCH_OK ||
        freed.outcome != NALLOC_DISPATCH_OK) {
      state.SkipWithError("allocation-runtime calloc lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
  state.SetBytesProcessed(state.iterations() *
                          static_cast<std::int64_t>(size_));
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, calloc_retained_lifecycle)
    ->Arg(64)
    ->Arg(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1)
    ->Arg((1 << 20) + 1);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, aligned_alloc_lifecycle)
(benchmark::State &state) {
  const auto alignment = static_cast<std::size_t>(state.range(1));
  if (!ready_ || alignment == 0U || size_ % alignment != 0U) {
    state.SkipWithError("allocation-runtime aligned_alloc setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    const nalloc_allocation_result allocated = nalloc_allocation_aligned_alloc(
        &runtime_, &thread_, alignment, size_, &address);
    benchmark::DoNotOptimize(address);
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate(&runtime_, &thread_, address);
    if (allocated.outcome != NALLOC_DISPATCH_OK ||
        freed.outcome != NALLOC_DISPATCH_OK) {
      state.SkipWithError("allocation-runtime aligned_alloc lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, aligned_alloc_lifecycle)
    ->Args({64, 64})
    ->Args({36864, 4096})
    ->Args({8192, 8192});

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, posix_memalign_lifecycle)
(benchmark::State &state) {
  const auto alignment = static_cast<std::size_t>(state.range(1));
  if (!ready_ || alignment == 0U) {
    state.SkipWithError("allocation-runtime posix_memalign setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    const nalloc_allocation_result allocated = nalloc_allocation_posix_memalign(
        &runtime_, &thread_, alignment, size_, &address);
    benchmark::DoNotOptimize(address);
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate(&runtime_, &thread_, address);
    if (allocated.outcome != NALLOC_DISPATCH_OK ||
        freed.outcome != NALLOC_DISPATCH_OK) {
      state.SkipWithError("allocation-runtime posix_memalign lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, posix_memalign_lifecycle)
    ->Args({65, 64})
    ->Args({32769, 4096})
    ->Args({65, 8192});

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, realloc_within_capacity)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("allocation-runtime realloc setup failed");
    return;
  }
  std::uintptr_t address = 0U;
  std::size_t usable = 0U;
  if (nalloc_allocation_try_allocate(&runtime_, &thread_, size_, 16U, &address)
              .outcome != NALLOC_DISPATCH_OK ||
      !nalloc_allocation_try_usable_size(&runtime_, address, &usable)) {
    state.SkipWithError("allocation-runtime initial allocation failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t resized = 0U;
    const nalloc_allocation_result result = nalloc_allocation_reallocate(
        &runtime_, &thread_, address, usable, &resized);
    benchmark::DoNotOptimize(resized);
    if (result.outcome != NALLOC_DISPATCH_OK || resized != address) {
      state.SkipWithError("allocation-runtime in-place realloc failed");
      break;
    }
  }
  benchmark::DoNotOptimize(
      nalloc_allocation_deallocate(&runtime_, &thread_, address));
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, realloc_within_capacity)
    ->Arg(65)
    ->Arg(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1)
    ->Arg((1 << 20) + 1);

BENCHMARK_DEFINE_F(AllocationRuntimeFixture, realloc_move_from_64)
(benchmark::State &state) {
  if (!ready_ || size_ <= 64U) {
    state.SkipWithError("allocation-runtime moving realloc setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t old_address = 0U;
    if (nalloc_allocation_try_allocate(&runtime_, &thread_, 64U, 16U,
                                       &old_address)
            .outcome != NALLOC_DISPATCH_OK) {
      state.SkipWithError("allocation-runtime old allocation failed");
      break;
    }
    // Timed user content makes the realloc copy observable.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    *(volatile std::uint8_t *)old_address = UINT8_C(0x5a);
    // NOLINTEND(performance-no-int-to-ptr)
    std::uintptr_t resized = 0U;
    const nalloc_allocation_result moved = nalloc_allocation_reallocate(
        &runtime_, &thread_, old_address, size_, &resized);
    benchmark::DoNotOptimize(resized);
    if (moved.outcome != NALLOC_DISPATCH_OK) {
      benchmark::DoNotOptimize(
          nalloc_allocation_deallocate(&runtime_, &thread_, old_address));
      state.SkipWithError("allocation-runtime moving realloc failed");
      break;
    }
    const nalloc_allocation_result freed =
        nalloc_allocation_deallocate(&runtime_, &thread_, resized);
    if (freed.outcome != NALLOC_DISPATCH_OK) {
      state.SkipWithError("allocation-runtime moving realloc free failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(AllocationRuntimeFixture, realloc_move_from_64)
    ->Arg(1024)
    ->Arg(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1)
    ->Arg((1 << 20) + 1);

} // namespace
