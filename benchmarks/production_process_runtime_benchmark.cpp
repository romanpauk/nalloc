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
    if (result.outcome != NALLOC_PROCESS_BOOTSTRAP_READY) {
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

} // namespace
