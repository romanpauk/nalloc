#include <array>
#include <chrono>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/node_reclamation.h"
#include "test-support/node_maintenance_records.h"
#include "test-support/owner_registry_records.h"

namespace {

class NodeReclamationFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    owner_count_ = static_cast<std::uint16_t>(state.range(0));
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_extent_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED ||
        !nalloc_test_node_maintenance_reset(0U) ||
        (owner_count_ != 0U &&
         !nalloc_test_owner_registry_record_range_reset(0U, owner_count_))) {
      return;
    }
    maintenance_ = nalloc_test_node_maintenance(0U);
    owners_ = nalloc_test_owner_registry_record(0U);
    runtime_ = {&layout_, &pool_, backend_};
    for (std::uint16_t index = 0U; index < owner_count_; ++index) {
      if (nalloc_owner_registry_activate(
              nalloc_test_owner_registry_record(index), index,
              &tokens_[index]) != NALLOC_OWNER_REGISTRY_OK) {
        return;
      }
      policies_[index] = policy_.owner_policy;
    }
    ready_ = maintenance_ != nullptr &&
             nalloc_page_slot_runtime_is_canonical(&runtime_) &&
             nalloc_extent_retention_cursor_initialize(&runtime_, &cursor_);
    if (!ready_) {
      return;
    }
    nalloc_node_reclamation_report report{};
    ready_ = step(&report) == NALLOC_NODE_MAINTENANCE_READY &&
             report.request_kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT;
  }

  void TearDown(const benchmark::State &) override {
    if (nalloc_extent_pool_has_reservation(&pool_)) {
      benchmark::DoNotOptimize(nalloc_extent_pool_release(backend_, &pool_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  nalloc_node_maintenance_status step(nalloc_node_reclamation_report *report) {
    return nalloc_node_reclamation_step(
        maintenance_, owners_, 0U, owner_count_, &runtime_, &policy_,
        owner_count_ == 0U ? nullptr : observations_.data(),
        owner_count_ == 0U ? nullptr : policies_.data(), &cursor_, report);
  }

  bool publish_owner_reports(std::uint16_t retained_pages,
                             nalloc_retention_outcome outcome) {
    for (std::uint16_t index = 0U; index < owner_count_; ++index) {
      nalloc_node_maintenance_request request{};
      nalloc_owner_registry_record *const owner =
          nalloc_test_owner_registry_record(index);
      if (nalloc_node_maintenance_owner_request_read(
              maintenance_, owner, tokens_[index], &request) !=
              NALLOC_NODE_MAINTENANCE_READY ||
          nalloc_node_maintenance_owner_report_publish(
              owner, tokens_[index], &request, retained_pages, outcome) !=
              NALLOC_NODE_MAINTENANCE_READY) {
        return false;
      }
    }
    return true;
  }

  bool publish_reclaim_request() {
    std::uint32_t generation = 0U;
    return nalloc_node_maintenance_publish_reclaim_request(
               maintenance_, owners_, owner_count_, 0U, &policy_.owner_policy,
               policies_.data(), 0U,
               &generation) == NALLOC_NODE_MAINTENANCE_READY;
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_extent_pool pool_{};
  nalloc_page_slot_runtime runtime_{};
  nalloc_node_maintenance *maintenance_{};
  nalloc_owner_registry_record *owners_{};
  nalloc_extent_retention_cursor cursor_{};
  std::array<nalloc_owner_token, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      tokens_{};
  std::array<nalloc_owner_retention, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      observations_{};
  std::array<nalloc_retention_policy, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      policies_{};
  nalloc_node_reclamation_policy policy_{
      0U,
      nalloc_retention_policy{0U, 4096U, 16U, 8U, 0U},
      nalloc_extent_retention_policy{64U, UINT16_MAX, 8U, 0U},
  };
  std::uint16_t owner_count_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(NodeReclamationFixture, report_decision)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("node reclamation setup failed");
    return;
  }
  nalloc_node_reclamation_report prior{};
  prior.request_kind = NALLOC_NODE_MAINTENANCE_REQUEST_REPORT;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    if (prior.request_kind == NALLOC_NODE_MAINTENANCE_REQUEST_NONE &&
        step(&prior) != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("report publication failed");
      break;
    }
    if (prior.request_kind == NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM &&
        step(&prior) != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("reclaim collection failed");
      break;
    }
    if (!publish_owner_reports(NALLOC_RETENTION_OWNER_PAGE_CAPACITY,
                               NALLOC_RETENTION_OK)) {
      state.SkipWithError("owner report publication failed");
      break;
    }

    const auto started = std::chrono::steady_clock::now();
    nalloc_node_maintenance_status status = step(&prior);
    const auto stopped = std::chrono::steady_clock::now();
    state.SetIterationTime(
        std::chrono::duration<double>(stopped - started).count());
    benchmark::DoNotOptimize(status);
    benchmark::DoNotOptimize(prior);
    const nalloc_node_maintenance_request_kind expected =
        owner_count_ == 0U ? NALLOC_NODE_MAINTENANCE_REQUEST_NONE
                           : NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM;
    if (status != NALLOC_NODE_MAINTENANCE_READY ||
        prior.request_kind != expected) {
      state.SkipWithError("report decision failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(NodeReclamationFixture, report_decision)
    ->Arg(0)
    ->Arg(1)
    ->Arg(64)
    ->Arg(1024)
    ->Arg(4095)
    ->UseManualTime();

BENCHMARK_DEFINE_F(NodeReclamationFixture, reclaim_collection)
(benchmark::State &state) {
  if (!ready_ || owner_count_ == 0U || !publish_reclaim_request() ||
      !publish_owner_reports(2048U, NALLOC_RETENTION_PARTIAL)) {
    state.SkipWithError("node reclaim collection setup failed");
    return;
  }
  nalloc_node_reclamation_report prior{};
  prior.request_kind = NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM;

  for (auto iteration : state) {
    static_cast<void>(iteration);
    const auto started = std::chrono::steady_clock::now();
    nalloc_node_maintenance_status status = step(&prior);
    const auto stopped = std::chrono::steady_clock::now();
    state.SetIterationTime(
        std::chrono::duration<double>(stopped - started).count());
    benchmark::DoNotOptimize(status);
    benchmark::DoNotOptimize(prior);
    if (status != NALLOC_NODE_MAINTENANCE_READY ||
        prior.request_kind != NALLOC_NODE_MAINTENANCE_REQUEST_REPORT) {
      state.SkipWithError("reclaim collection failed");
      break;
    }

    const bool reset = publish_reclaim_request() &&
                       publish_owner_reports(2048U, NALLOC_RETENTION_PARTIAL);
    if (!reset) {
      state.SkipWithError("reclaim collection reset failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * owner_count_);
}

BENCHMARK_REGISTER_F(NodeReclamationFixture, reclaim_collection)
    ->Arg(1)
    ->Arg(64)
    ->Arg(1024)
    ->Arg(4095)
    ->UseManualTime();

} // namespace
