#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/run_plane.h"

namespace {

class RunPlaneFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK) {
      return;
    }
    nalloc_run_head_record *record = nullptr;
    ready_ = nalloc_run_plane_prepare(&layout_, nalloc_page_id_make(0U),
                                      nalloc_owner_token_make(UINT32_C(41)),
                                      backend_, &record)
                     .outcome == NALLOC_METADATA_TRANSACTION_READY &&
             record != nullptr;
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

BENCHMARK_DEFINE_F(RunPlaneFixture, resolve_ready)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("run-plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_run_head_record *record = nullptr;
    bool resolved =
        nalloc_run_plane_resolve(&layout_, nalloc_page_id_make(0U), &record);
    benchmark::DoNotOptimize(resolved);
    benchmark::DoNotOptimize(record);
  }
}

BENCHMARK_REGISTER_F(RunPlaneFixture, resolve_ready);

BENCHMARK_DEFINE_F(RunPlaneFixture, resolve_unready)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("run-plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_run_head_record *record = nullptr;
    bool resolved = nalloc_run_plane_resolve(
        &layout_, nalloc_page_id_make(UINT32_C(128)), &record);
    benchmark::DoNotOptimize(resolved);
    benchmark::DoNotOptimize(record);
  }
}

BENCHMARK_REGISTER_F(RunPlaneFixture, resolve_unready);

BENCHMARK_DEFINE_F(RunPlaneFixture, checked_location)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("run-plane setup failed");
    return;
  }
  const nalloc_page_id page = nalloc_page_id_make(
      state.range(0) == 0 ? 0U : layout_.geometry.page_count - UINT32_C(1));
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_geometry_run_commit_location location{};
    bool mapped = nalloc_geometry_layout_run_commit_location_checked(
        &layout_, page, &location);
    benchmark::DoNotOptimize(mapped);
    benchmark::DoNotOptimize(location);
  }
}

BENCHMARK_REGISTER_F(RunPlaneFixture, checked_location)
    ->ArgName("last")
    ->Arg(0)
    ->Arg(1);

} // namespace
