#include <array>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/node_maintenance.h"
#include "test-support/node_maintenance_records.h"
#include "test-support/owner_registry_records.h"

namespace {

constexpr nalloc_retention_policy owner_policy{0U, 4096U, 16U, 8U, 0U};

std::array<nalloc_owner_token, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
prepare(std::uint16_t owner_count) {
  std::array<nalloc_owner_token, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX> tokens{};
  if (!nalloc_test_node_maintenance_reset(0U) ||
      !nalloc_test_owner_registry_record_range_reset(0U, owner_count)) {
    return tokens;
  }
  for (std::uint16_t index = 0U; index < owner_count; ++index) {
    if (nalloc_owner_registry_activate(nalloc_test_owner_registry_record(index),
                                       index, &tokens[index]) !=
        NALLOC_OWNER_REGISTRY_OK) {
      tokens.fill(nalloc_owner_token_invalid());
      return tokens;
    }
  }
  return tokens;
}

void publish_report_request(benchmark::State &state) {
  if (!nalloc_test_node_maintenance_reset(0U)) {
    state.SkipWithError("maintenance preparation failed");
    return;
  }
  nalloc_node_maintenance *const maintenance = nalloc_test_node_maintenance(0U);
  std::uint32_t generation = 0U;
  for (auto _ : state) {
    const nalloc_node_maintenance_status status =
        nalloc_node_maintenance_publish_report_request(
            maintenance, NALLOC_NODE_RETENTION_PAGE_CAPACITY / 2U, &generation);
    if (status != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("report request publication failed");
      break;
    }
    benchmark::DoNotOptimize(generation);
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations());
}

void publish_reclaim_request(benchmark::State &state) {
  const auto owner_count = static_cast<std::uint16_t>(state.range(0));
  const auto tokens = prepare(owner_count);
  nalloc_node_maintenance *const maintenance = nalloc_test_node_maintenance(0U);
  nalloc_owner_registry_record *const owners =
      nalloc_test_owner_registry_record(0U);
  std::array<nalloc_retention_policy, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      policies{};
  policies.fill(nalloc_retention_policy{2048U, 4096U, 16U, 8U, 0U});
  std::uint32_t generation = 0U;
  if (!nalloc_owner_token_is_valid(tokens[0])) {
    state.SkipWithError("owner preparation failed");
    return;
  }
  for (auto _ : state) {
    const nalloc_node_maintenance_status status =
        nalloc_node_maintenance_publish_reclaim_request(
            maintenance, owners, owner_count,
            NALLOC_NODE_RETENTION_PAGE_CAPACITY / 2U, &owner_policy,
            policies.data(), NALLOC_EXTENT_RETENTION_PAGE_CAPACITY / 2U,
            &generation);
    if (status != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("reclaim request publication failed");
      break;
    }
    benchmark::DoNotOptimize(generation);
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * owner_count);
}

void owner_reclaim_request_read(benchmark::State &state) {
  const auto tokens = prepare(1U);
  nalloc_node_maintenance *const maintenance = nalloc_test_node_maintenance(0U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  const nalloc_retention_policy policy{2048U, 4096U, 16U, 8U, 0U};
  std::uint32_t generation = 0U;
  if (nalloc_node_maintenance_publish_reclaim_request(
          maintenance, owner, 1U, NALLOC_NODE_RETENTION_PAGE_CAPACITY / 2U,
          &owner_policy, &policy, NALLOC_EXTENT_RETENTION_PAGE_CAPACITY / 2U,
          &generation) != NALLOC_NODE_MAINTENANCE_READY) {
    state.SkipWithError("request preparation failed");
    return;
  }
  for (auto _ : state) {
    nalloc_node_maintenance_request request{};
    const nalloc_node_maintenance_status status =
        nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                   tokens[0], &request);
    if (status != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("owner request read failed");
      break;
    }
    benchmark::DoNotOptimize(request);
  }
}

void owner_report_request_read(benchmark::State &state) {
  const auto tokens = prepare(1U);
  nalloc_node_maintenance *const maintenance = nalloc_test_node_maintenance(0U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  std::uint32_t generation = 0U;
  if (nalloc_node_maintenance_publish_report_request(
          maintenance, 4096U, &generation) != NALLOC_NODE_MAINTENANCE_READY) {
    state.SkipWithError("request preparation failed");
    return;
  }
  for (auto _ : state) {
    nalloc_node_maintenance_request request{};
    const nalloc_node_maintenance_status status =
        nalloc_node_maintenance_owner_request_read(maintenance, owner,
                                                   tokens[0], &request);
    if (status != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("owner request read failed");
      break;
    }
    benchmark::DoNotOptimize(request);
  }
}

void owner_report_publish(benchmark::State &state) {
  const auto tokens = prepare(1U);
  nalloc_node_maintenance *const maintenance = nalloc_test_node_maintenance(0U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  std::uint32_t generation = 0U;
  nalloc_node_maintenance_request request{};
  if (nalloc_node_maintenance_publish_report_request(
          maintenance, 4096U, &generation) != NALLOC_NODE_MAINTENANCE_READY ||
      nalloc_node_maintenance_owner_request_read(maintenance, owner, tokens[0],
                                                 &request) !=
          NALLOC_NODE_MAINTENANCE_READY) {
    state.SkipWithError("report preparation failed");
    return;
  }
  for (auto _ : state) {
    const nalloc_node_maintenance_status status =
        nalloc_node_maintenance_owner_report_publish(
            owner, tokens[0], &request, 2048U, NALLOC_RETENTION_OK);
    if (status != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("owner report publication failed");
      break;
    }
    benchmark::ClobberMemory();
  }
}

void coordinator_report_read(benchmark::State &state) {
  const auto tokens = prepare(1U);
  nalloc_node_maintenance *const maintenance = nalloc_test_node_maintenance(0U);
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(0U);
  std::uint32_t generation = 0U;
  nalloc_node_maintenance_request request{};
  if (nalloc_node_maintenance_publish_report_request(
          maintenance, 4096U, &generation) != NALLOC_NODE_MAINTENANCE_READY ||
      nalloc_node_maintenance_owner_request_read(maintenance, owner, tokens[0],
                                                 &request) !=
          NALLOC_NODE_MAINTENANCE_READY ||
      nalloc_node_maintenance_owner_report_publish(
          owner, tokens[0], &request, 2048U, NALLOC_RETENTION_OK) !=
          NALLOC_NODE_MAINTENANCE_READY) {
    state.SkipWithError("report preparation failed");
    return;
  }
  for (auto _ : state) {
    nalloc_node_maintenance_report report{};
    const nalloc_node_maintenance_status status =
        nalloc_node_maintenance_owner_report_read(owner, tokens[0], generation,
                                                  &report);
    if (status != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("coordinator report read failed");
      break;
    }
    benchmark::DoNotOptimize(report);
  }
}

void collect_owner_reports(benchmark::State &state, bool leave_missing) {
  const auto owner_count = static_cast<std::uint16_t>(state.range(0));
  const auto tokens = prepare(owner_count);
  nalloc_node_maintenance *const maintenance = nalloc_test_node_maintenance(0U);
  nalloc_owner_registry_record *const owners =
      nalloc_test_owner_registry_record(0U);
  std::uint32_t generation = 0U;
  if (!nalloc_owner_token_is_valid(tokens[0]) ||
      nalloc_node_maintenance_publish_report_request(
          maintenance, NALLOC_NODE_RETENTION_PAGE_CAPACITY / 2U, &generation) !=
          NALLOC_NODE_MAINTENANCE_READY) {
    state.SkipWithError("collection preparation failed");
    return;
  }
  for (std::uint16_t index = 0U; index < owner_count; ++index) {
    if (leave_missing && index % 4U == 0U) {
      continue;
    }
    nalloc_node_maintenance_request request{};
    if (nalloc_node_maintenance_owner_request_read(
            maintenance, nalloc_test_owner_registry_record(index),
            tokens[index], &request) != NALLOC_NODE_MAINTENANCE_READY ||
        nalloc_node_maintenance_owner_report_publish(
            nalloc_test_owner_registry_record(index), tokens[index], &request,
            index, NALLOC_RETENTION_OK) != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("owner report preparation failed");
      return;
    }
  }
  std::array<nalloc_owner_retention, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX>
      retention{};
  for (auto _ : state) {
    const nalloc_node_maintenance_status status =
        nalloc_node_maintenance_collect_owner_reports(
            maintenance, owners, 0U, owner_count, generation, retention.data());
    if (status != NALLOC_NODE_MAINTENANCE_READY) {
      state.SkipWithError("owner report collection failed");
      break;
    }
    benchmark::DoNotOptimize(retention.data());
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * owner_count);
}

void collect_complete_owner_reports(benchmark::State &state) {
  collect_owner_reports(state, false);
}

void collect_missing_owner_reports(benchmark::State &state) {
  collect_owner_reports(state, true);
}

BENCHMARK(publish_report_request);
BENCHMARK(publish_reclaim_request)->Arg(1)->Arg(64)->Arg(1024)->Arg(4095);
BENCHMARK(owner_report_request_read);
BENCHMARK(owner_reclaim_request_read);
BENCHMARK(owner_report_publish);
BENCHMARK(coordinator_report_read);
BENCHMARK(collect_complete_owner_reports)
    ->Arg(1)
    ->Arg(64)
    ->Arg(1024)
    ->Arg(4095);
BENCHMARK(collect_missing_owner_reports)->Arg(1)->Arg(64)->Arg(1024)->Arg(4095);

} // namespace
