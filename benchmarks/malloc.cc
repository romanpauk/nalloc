#include "../experiments/binding.h"
#include <array>
#include <benchmark/benchmark.h>
#include <sys/resource.h>
#include <unistd.h>

enum class Pattern { local, touched, phase, resize };

static void touch(void *pointer, size_t bytes, size_t page) {
  auto *data = static_cast<unsigned char *>(pointer);
  for (size_t offset = 0; offset < bytes; offset += page) {
    data[offset] = 73;
  }
  data[bytes - 1] = 73;
}

static void allocation(benchmark::State &state, Pattern pattern) {
  const auto size = static_cast<size_t>(state.range(0));
  const auto batch = static_cast<size_t>(state.range(1));
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  std::array<void *, 256> pointers{};
  const size_t sizes[] = {16, 80, 176, 2048, 2176, 8193, 65537};
  size_t phase = 0;
  struct rusage before{}, after{};
  (void)getrusage(RUSAGE_THREAD, &before);
  while (
      state.KeepRunningBatch(static_cast<benchmark::IterationCount>(batch))) {
    size_t bytes = pattern == Pattern::phase ? sizes[phase++ % 7U] : size;
    bool ok = true;
    for (size_t i = 0; i < batch; ++i) {
      pointers[i] = malloc(bytes);
      if (pointers[i] == nullptr) {
        ok = false;
        break;
      }
      if (pattern != Pattern::local) {
        touch(pointers[i], bytes, page);
      }
      if (pattern == Pattern::resize) {
        void *next = realloc(pointers[i], bytes * 2 + 1);
        if (next == nullptr) {
          ok = false;
          break;
        }
        pointers[i] = next;
      }
      benchmark::DoNotOptimize(pointers[i]);
    }
    benchmark::ClobberMemory();
    for (size_t i = 0; i < batch; ++i) {
      free(pointers[i]);
      pointers[i] = nullptr;
    }
    if (!ok) {
      state.SkipWithError("allocation failed");
      break;
    }
  }
  (void)getrusage(RUSAGE_THREAD, &after);
  state.SetItemsProcessed(state.iterations());
  state.counters["minor_faults_per_item"] = benchmark::Counter(
      static_cast<double>(after.ru_minflt - before.ru_minflt),
      benchmark::Counter::kAvgIterations);
}

BENCHMARK_CAPTURE(allocation, local, Pattern::local)
    ->Args({16, 1})
    ->Args({16, 64})
    ->Args({2176, 64})
    ->Args({65537, 16})
    ->Args({2097152, 1})
    ->Threads(1)
    ->Threads(4);
BENCHMARK_CAPTURE(allocation, touched, Pattern::touched)
    ->Args({16, 64})
    ->Args({2176, 64})
    ->Args({65537, 16})
    ->Args({2097152, 1})
    ->Threads(1)
    ->Threads(4);
BENCHMARK_CAPTURE(allocation, phase, Pattern::phase)->Args({0, 64});
BENCHMARK_CAPTURE(allocation, resize, Pattern::resize)
    ->Args({17, 64})
    ->Args({2177, 64})
    ->Args({65537, 16});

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
