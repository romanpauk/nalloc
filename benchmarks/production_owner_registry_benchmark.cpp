#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/owner_registry.h"
#include "test-support/owner_registry_records.h"

namespace {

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

BENCHMARK(owner_registry_lifecycle);
} // namespace
