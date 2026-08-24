#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/node_pool.h"

namespace {

class NodePoolFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    group_count_ = static_cast<std::uint32_t>(state.range(0));
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK) {
      return;
    }
    ready_ = nalloc_node_pool_bootstrap(backend_, &layout_,
                                        {0U, group_count_, 0U, 1U}, &pool_)
                 .outcome == NALLOC_NODE_POOL_BOOTSTRAP_READY;
  }

  void TearDown(const benchmark::State &) override {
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
  std::uint32_t group_count_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(NodePoolFixture, resolve_components)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("node-pool setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_node_pool_components components{};
    bool resolved = nalloc_node_pool_resolve(&pool_, &layout_, &components);
    benchmark::DoNotOptimize(resolved);
    benchmark::DoNotOptimize(components.claim_groups);
    benchmark::DoNotOptimize(components.registry_records);
  }
}

BENCHMARK_REGISTER_F(NodePoolFixture, resolve_components)
    ->ArgName("groups")
    ->Arg(1)
    ->Arg(2048);

BENCHMARK_DEFINE_F(NodePoolFixture, bootstrap_release_ready_registry)
(benchmark::State &state) {
  if (!ready_ || nalloc_node_pool_release(backend_, &pool_) != NALLOC_VM_OK) {
    state.SkipWithError("node-pool setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_node_pool candidate{};
    const nalloc_node_pool_result result = nalloc_node_pool_bootstrap(
        backend_, &layout_, {0U, group_count_, 0U, 1U}, &candidate);
    bool completed =
        result.outcome == NALLOC_NODE_POOL_BOOTSTRAP_READY &&
        nalloc_node_pool_release(backend_, &candidate) == NALLOC_VM_OK;
    benchmark::DoNotOptimize(completed);
  }
}

BENCHMARK_REGISTER_F(NodePoolFixture, bootstrap_release_ready_registry)
    ->ArgName("groups")
    ->Arg(1)
    ->Arg(2048);

} // namespace
