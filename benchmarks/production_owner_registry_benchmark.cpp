#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/owner_registry.h"
#include "test-support/owner_registry_records.h"
#include "test-support/run_head_records.h"

namespace {

nalloc_run_head_fields benchmark_run_fields() {
  return {32768U, 8U, 0U, 0U, 12U, NALLOC_RUN_HEAD_FLAG_COMMITTED};
}

void owner_registry_lifecycle(benchmark::State &state) {
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(16U);
  if (!nalloc_test_owner_registry_record_reset(16U) || record == nullptr) {
    state.SkipWithError("owner-registry setup failed");
    return;
  }
  nalloc_owner_token token{};
  if (nalloc_owner_registry_activate(record, 16U, &token) !=
      NALLOC_OWNER_REGISTRY_OK) {
    state.SkipWithError("owner-registry activation failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool succeeded = nalloc_owner_registry_abandon(record, token) ==
                         NALLOC_OWNER_REGISTRY_OK &&
                     nalloc_owner_registry_begin_adoption(record, token) ==
                         NALLOC_OWNER_REGISTRY_OK &&
                     nalloc_owner_registry_publish_adopted(record, token) ==
                         NALLOC_OWNER_REGISTRY_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void owner_registry_publisher_lease(benchmark::State &state) {
  static nalloc_owner_registry_record *const record = [] {
    if (!nalloc_test_owner_registry_record_reset(17U)) {
      return static_cast<nalloc_owner_registry_record *>(nullptr);
    }
    return nalloc_test_owner_registry_record(17U);
  }();
  static const nalloc_owner_token token = [] {
    nalloc_owner_token active{};
    if (record == nullptr ||
        nalloc_owner_registry_activate(record, 17U, &active) !=
            NALLOC_OWNER_REGISTRY_OK) {
      return nalloc_owner_token_invalid();
    }
    return active;
  }();
  if (record == nullptr || !nalloc_owner_token_is_valid(token)) {
    state.SkipWithError("owner-registry setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool succeeded = nalloc_owner_registry_publisher_acquire(record, token) ==
                         NALLOC_OWNER_REGISTRY_OK &&
                     nalloc_owner_registry_publisher_release(record, token) ==
                         NALLOC_OWNER_REGISTRY_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void owner_registry_empty_drain(benchmark::State &state) {
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(18U);
  nalloc_owner_token token{};
  if (!nalloc_test_owner_registry_record_reset(18U) || record == nullptr ||
      nalloc_owner_registry_activate(record, 18U, &token) !=
          NALLOC_OWNER_REGISTRY_OK) {
    state.SkipWithError("owner-registry setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_page_id first{};
    bool succeeded = nalloc_owner_registry_take_returned_runs(
                         record, token, &first) == NALLOC_OWNER_REGISTRY_OK &&
                     !nalloc_page_id_is_valid(first);
    benchmark::DoNotOptimize(succeeded);
  }
}

void owner_registry_return_lifetime(benchmark::State &state) {
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(19U);
  nalloc_run_head_record *const run = nalloc_test_run_head_record(400U);
  nalloc_owner_token token{};
  if (!nalloc_test_owner_registry_record_reset(19U) ||
      !nalloc_test_run_head_record_reset(400U) || owner == nullptr ||
      run == nullptr ||
      nalloc_owner_registry_activate(owner, 19U, &token) !=
          NALLOC_OWNER_REGISTRY_OK) {
    state.SkipWithError("returned-run setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_run_head_stamp stamp{};
    nalloc_page_id first{};
    nalloc_page_id next{};
    bool succeeded =
        nalloc_run_head_activate(run, token, benchmark_run_fields(), &stamp) ==
            NALLOC_RUN_HEAD_OK &&
        nalloc_owner_registry_return_run(owner, token,
                                         nalloc_page_id_make(400U), run,
                                         stamp) == NALLOC_OWNER_REGISTRY_OK &&
        nalloc_owner_registry_take_returned_runs(owner, token, &first) ==
            NALLOC_OWNER_REGISTRY_OK &&
        first.value == 400U &&
        nalloc_run_head_returned_next_read(run, stamp, &next) &&
        !nalloc_page_id_is_valid(next) &&
        nalloc_run_head_begin_retire(run, stamp, NALLOC_RUN_HEAD_RETURNED) ==
            NALLOC_RUN_HEAD_OK &&
        nalloc_run_head_finish_retire(run, stamp) == NALLOC_RUN_HEAD_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

BENCHMARK(owner_registry_lifecycle);
BENCHMARK(owner_registry_publisher_lease)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);
BENCHMARK(owner_registry_empty_drain);
BENCHMARK(owner_registry_return_lifetime);

} // namespace
