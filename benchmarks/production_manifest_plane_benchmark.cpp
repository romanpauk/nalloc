#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/manifest_plane.h"

namespace {

class ManifestPlaneFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK) {
      return;
    }
    nalloc_owned_chunk_manifest *manifest = nullptr;
    ready_ = nalloc_manifest_plane_prepare(
                 &layout_, 0U, nalloc_owner_token_make(UINT32_C(41)), backend_,
                 &manifest)
                     .outcome == NALLOC_METADATA_TRANSACTION_READY &&
             manifest != nullptr;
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
  bool ready_{};
};

BENCHMARK_DEFINE_F(ManifestPlaneFixture, resolve_ready)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("manifest-plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owned_chunk_manifest *manifest = nullptr;
    bool resolved = nalloc_manifest_plane_resolve(&layout_, 0U, &manifest);
    benchmark::DoNotOptimize(resolved);
    benchmark::DoNotOptimize(manifest);
  }
}

BENCHMARK_REGISTER_F(ManifestPlaneFixture, resolve_ready);

BENCHMARK_DEFINE_F(ManifestPlaneFixture, resolve_unready)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("manifest-plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owned_chunk_manifest *manifest = nullptr;
    bool resolved = nalloc_manifest_plane_resolve(&layout_, 64U, &manifest);
    benchmark::DoNotOptimize(resolved);
    benchmark::DoNotOptimize(manifest);
  }
}

BENCHMARK_REGISTER_F(ManifestPlaneFixture, resolve_unready);

BENCHMARK_DEFINE_F(ManifestPlaneFixture, checked_location)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("manifest-plane setup failed");
    return;
  }
  const std::uint16_t slot =
      state.range(0) == 0 ? 0U : NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT - 1U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t address = 0U;
    bool mapped = nalloc_geometry_layout_manifest_record_checked(&layout_, slot,
                                                                 &address);
    benchmark::DoNotOptimize(mapped);
    benchmark::DoNotOptimize(address);
  }
}

BENCHMARK_REGISTER_F(ManifestPlaneFixture, checked_location)
    ->ArgName("last")
    ->Arg(0)
    ->Arg(1);

} // namespace
