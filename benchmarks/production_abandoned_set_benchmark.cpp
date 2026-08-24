#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/abandoned_set.h"
#include "test-support/abandoned_sets.h"
#include "test-support/owner_registry_records.h"

namespace {

bool reset_registry_prefix(std::uint16_t count) {
  return nalloc_test_owner_registry_record_range_reset(0U, count);
}

void abandoned_set_signaled_lifecycle(benchmark::State &state) {
  constexpr std::uint16_t count = 64U;
  nalloc_abandoned_set *const set = nalloc_test_abandoned_set(0U);
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_token token{};
  if (!nalloc_test_abandoned_set_reset(0U) || !reset_registry_prefix(count) ||
      set == nullptr || record == nullptr ||
      nalloc_owner_registry_activate(record, 0U, &token) !=
          NALLOC_OWNER_REGISTRY_OK) {
    state.SkipWithError("abandoned-set setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owner_token adopting{};
    bool succeeded =
        nalloc_owner_registry_abandon(record, token) ==
            NALLOC_OWNER_REGISTRY_OK &&
        nalloc_abandoned_set_publish(set, record, count, token) ==
            NALLOC_ABANDONED_SET_OK &&
        nalloc_abandoned_set_try_adopt(set, record, count, 0U, 1U, &adopting) ==
            NALLOC_ABANDONED_SET_OK &&
        adopting.value == token.value &&
        nalloc_owner_registry_publish_adopted(record, token) ==
            NALLOC_OWNER_REGISTRY_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void abandoned_set_missing_signal_last_slot(benchmark::State &state) {
  constexpr std::uint16_t count = 64U;
  constexpr std::uint16_t slot = count - 1U;
  nalloc_abandoned_set *const set = nalloc_test_abandoned_set(1U);
  nalloc_owner_registry_record *const records =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(slot);
  nalloc_owner_token token{};
  if (!nalloc_test_abandoned_set_reset(1U) || !reset_registry_prefix(count) ||
      set == nullptr || records == nullptr || record == nullptr ||
      nalloc_owner_registry_activate(record, slot, &token) !=
          NALLOC_OWNER_REGISTRY_OK) {
    state.SkipWithError("abandoned-set setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owner_token adopting{};
    bool succeeded =
        nalloc_owner_registry_abandon(record, token) ==
            NALLOC_OWNER_REGISTRY_OK &&
        nalloc_abandoned_set_try_adopt(set, records, count, 0U, 1U,
                                       &adopting) == NALLOC_ABANDONED_SET_OK &&
        adopting.value == token.value &&
        nalloc_owner_registry_publish_adopted(record, token) ==
            NALLOC_OWNER_REGISTRY_OK;
    benchmark::DoNotOptimize(succeeded);
  }
}

void abandoned_set_empty_group_scan(benchmark::State &state) {
  constexpr std::uint16_t count = 64U;
  nalloc_abandoned_set *const set = nalloc_test_abandoned_set(3U);
  nalloc_owner_registry_record *const records =
      nalloc_test_owner_registry_record(0U);
  if (!nalloc_test_abandoned_set_reset(3U) || !reset_registry_prefix(count) ||
      set == nullptr || records == nullptr) {
    state.SkipWithError("abandoned-set setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owner_token output{};
    bool empty =
        nalloc_abandoned_set_try_adopt(set, records, count, 0U, 1U, &output) ==
        NALLOC_ABANDONED_SET_NONE;
    benchmark::DoNotOptimize(empty);
  }
}

void abandoned_set_duplicate_publish(benchmark::State &state) {
  static nalloc_abandoned_set *const set = [] {
    if (!nalloc_test_abandoned_set_reset(2U)) {
      return static_cast<nalloc_abandoned_set *>(nullptr);
    }
    return nalloc_test_abandoned_set(2U);
  }();
  static nalloc_owner_registry_record *const record = [] {
    if (!nalloc_test_owner_registry_record_reset(192U)) {
      return static_cast<nalloc_owner_registry_record *>(nullptr);
    }
    return nalloc_test_owner_registry_record(192U);
  }();
  static const nalloc_owner_token token = [] {
    nalloc_owner_token active{};
    if (record == nullptr ||
        nalloc_owner_registry_activate(record, 192U, &active) !=
            NALLOC_OWNER_REGISTRY_OK ||
        nalloc_owner_registry_abandon(record, active) !=
            NALLOC_OWNER_REGISTRY_OK) {
      return nalloc_owner_token_invalid();
    }
    return active;
  }();
  if (set == nullptr || record == nullptr ||
      !nalloc_owner_token_is_valid(token)) {
    state.SkipWithError("abandoned-set setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool published =
        nalloc_abandoned_set_publish(set, nalloc_test_owner_registry_record(0U),
                                     256U, token) == NALLOC_ABANDONED_SET_OK;
    benchmark::DoNotOptimize(published);
  }
}

BENCHMARK(abandoned_set_signaled_lifecycle);
BENCHMARK(abandoned_set_missing_signal_last_slot);
BENCHMARK(abandoned_set_empty_group_scan);
BENCHMARK(abandoned_set_duplicate_publish)
    ->Threads(1)
    ->Threads(2)
    ->Threads(4)
    ->Threads(8);

} // namespace
