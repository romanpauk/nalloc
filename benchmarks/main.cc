#include "../experiments/binding.h"
#include <benchmark/benchmark.h>

// nalloc_bench: every case calls the standard allocation functions, so the
// allocator is chosen by the environment (LD_PRELOAD); the provider is checked
// before anything runs and recorded in the report context.
int main(int argc, char **argv) {
  const char *provider = allocation_provider();
  if (provider == nullptr) {
    return 1;
  }
  benchmark::AddCustomContext("allocation_provider", provider);
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
}
