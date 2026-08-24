#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/registry_plane.h"

namespace {

class RegistryPlaneFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK) {
      return;
    }
    nalloc_owner_registry_record *record = nullptr;
    ready_ = nalloc_registry_plane_prepare(
                 &layout_, 0U, nalloc_owner_token_make(UINT32_C(41)), backend_,
                 &record)
                     .outcome == NALLOC_METADATA_TRANSACTION_READY &&
             record != nullptr &&
             nalloc_owner_registry_activate(record, 0U, &token_) ==
                 NALLOC_OWNER_REGISTRY_OK;
  }

  void TearDown(const benchmark::State &) override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_owner_token token_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(RegistryPlaneFixture, resolve_ready)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("registry-plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owner_registry_record *record = nullptr;
    bool resolved = nalloc_registry_plane_resolve(&layout_, 0U, &record);
    benchmark::DoNotOptimize(resolved);
    benchmark::DoNotOptimize(record);
  }
}

BENCHMARK_REGISTER_F(RegistryPlaneFixture, resolve_ready);

BENCHMARK_DEFINE_F(RegistryPlaneFixture, resolve_unready)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("registry-plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owner_registry_record *record = nullptr;
    bool resolved = nalloc_registry_plane_resolve(&layout_, 64U, &record);
    benchmark::DoNotOptimize(resolved);
    benchmark::DoNotOptimize(record);
  }
}

BENCHMARK_REGISTER_F(RegistryPlaneFixture, resolve_unready);

BENCHMARK_DEFINE_F(RegistryPlaneFixture, resolve_token)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("registry-plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owner_registry_record *record = nullptr;
    bool resolved =
        nalloc_registry_plane_resolve_token(&layout_, token_, &record);
    benchmark::DoNotOptimize(resolved);
    benchmark::DoNotOptimize(record);
  }
}

BENCHMARK_REGISTER_F(RegistryPlaneFixture, resolve_token);

BENCHMARK_DEFINE_F(RegistryPlaneFixture, checked_location)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("registry-plane setup failed");
    return;
  }
  const std::uint16_t slot =
      state.range(0) == 0 ? 0U : NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT - 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    bool mapped = nalloc_geometry_layout_registry_record_checked(&layout_, slot,
                                                                 &address);
    benchmark::DoNotOptimize(mapped);
    benchmark::DoNotOptimize(address);
  }
}

BENCHMARK_REGISTER_F(RegistryPlaneFixture, checked_location)
    ->ArgName("last")
    ->Arg(0)
    ->Arg(1);

} // namespace
