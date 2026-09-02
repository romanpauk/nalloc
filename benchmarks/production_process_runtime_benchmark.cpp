#include <array>
#include <chrono>

#include <benchmark/benchmark.h>

#include "nalloc/internal/process_runtime.h"

namespace {

void ProcessRuntimeBootstrapRelease(benchmark::State &state) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  for (auto _ : state) {
    static_cast<void>(_);
    nalloc_process_runtime runtime{};
    const nalloc_process_result result =
        nalloc_process_runtime_bootstrap(backend, NALLOC_GEOMETRY_G1, &runtime);
    if (result.outcome != NALLOC_PROCESS_BOOTSTRAP_PUBLISHED) {
      if (runtime.backend != nullptr) {
        static_cast<void>(nalloc_process_runtime_release(&runtime));
      }
      state.SkipWithError("platform process bootstrap failed");
      break;
    }
    benchmark::ClobberMemory();
    if (nalloc_process_runtime_release(&runtime) != NALLOC_VM_OK) {
      state.SkipWithError("platform process release failed");
      break;
    }
  }
}

BENCHMARK(ProcessRuntimeBootstrapRelease);

class ProcessReclamationFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    const nalloc_process_result bootstrapped = nalloc_process_runtime_bootstrap(
        nalloc_vm_platform_backend(), NALLOC_GEOMETRY_G1, &runtime_);
    ready_ = bootstrapped.outcome == NALLOC_PROCESS_BOOTSTRAP_PUBLISHED &&
             nalloc_extent_retention_cursor_initialize(&runtime_.page_slots,
                                                       &cursor_);
    if (ready_) {
      ready_ = step() == NALLOC_NODE_MAINTENANCE_READY &&
               report_.request_kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT;
    }
  }

  void TearDown(const benchmark::State &) override {
    if (runtime_.backend != nullptr) {
      benchmark::DoNotOptimize(nalloc_process_runtime_release(&runtime_));
    }
  }

protected:
  nalloc_node_maintenance_status step() {
    return nalloc_process_reclamation_step(
        &runtime_, &policy_, observations_.data(), policies_.data(), &cursor_,
        &report_);
  }

  nalloc_process_runtime runtime_{};
  std::array<nalloc_owner_retention, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      observations_{};
  std::array<nalloc_retention_policy, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      policies_{};
  nalloc_extent_retention_cursor cursor_{};
  nalloc_node_reclamation_report report_{};
  nalloc_node_reclamation_policy policy_{
      0U,
      nalloc_retention_policy{0U, NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 1U,
                              NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U},
      nalloc_extent_retention_policy{NALLOC_EXTENT_RETENTION_PAGE_CAPACITY,
                                     UINT16_MAX, UINT8_MAX, 0U},
  };
  bool ready_{};
};

BENCHMARK_DEFINE_F(ProcessReclamationFixture, report_decision)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("process reclamation setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const auto started = std::chrono::steady_clock::now();
    nalloc_node_maintenance_status status = step();
    const auto stopped = std::chrono::steady_clock::now();
    state.SetIterationTime(
        std::chrono::duration<double>(stopped - started).count());
    benchmark::DoNotOptimize(status);
    benchmark::DoNotOptimize(report_);
    if (status != NALLOC_NODE_MAINTENANCE_READY ||
        report_.request_kind != NALLOC_NODE_MAINTENANCE_REQUEST_NONE) {
      state.SkipWithError("process report decision failed");
      break;
    }
    if (step() != NALLOC_NODE_MAINTENANCE_READY ||
        report_.request_kind != NALLOC_NODE_MAINTENANCE_REQUEST_REPORT) {
      state.SkipWithError("process report reset failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(ProcessReclamationFixture, report_decision)
    ->UseManualTime();

} // namespace
