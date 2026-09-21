#include "../experiments/binding.h"
#include <array>
#include <atomic>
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
    ->Args({80, 64})
    ->Args({176, 64})
    ->Args({2176, 64})
    ->Args({65537, 16})
    ->Args({2097152, 1})
    ->Threads(1)
    ->Threads(4);
BENCHMARK_CAPTURE(allocation, small, Pattern::local)
    ->ArgsProduct({{16,  32,  48,  64,   80,   96,   112,  128,
                    160, 192, 224, 256,  320,  384,  448,  512,
                    640, 768, 896, 1024, 1280, 1536, 1792, 2048},
                   {64}})
    ->Threads(1);
BENCHMARK_CAPTURE(allocation, touched, Pattern::touched)
    ->Args({16, 64})
    ->Args({80, 64})
    ->Args({176, 64})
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

static void rolling(benchmark::State &state) {
  const auto size = static_cast<size_t>(state.range(0));
  std::array<void *, 256> pointers{};
  const size_t sizes[] = {16, 80, 176, 2048, 2176, 8193, 65537, 262145};
  uint32_t random = 17;
  auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  struct rusage before{}, after{};
  (void)getrusage(RUSAGE_THREAD, &before);
  while (state.KeepRunning()) {
    random = random * 1664525U + 1013904223U;
    void *&pointer = pointers[(random >> 16U) % pointers.size()];
    free(pointer);
    size_t bytes = size == 0 ? sizes[(random >> 24U) % 8U] : size;
    pointer = malloc(bytes);
    if (pointer == nullptr) {
      state.SkipWithError("allocation failed");
      break;
    }
    touch(pointer, bytes, page);
    benchmark::DoNotOptimize(pointer);
  }
  (void)getrusage(RUSAGE_THREAD, &after);
  for (void *pointer : pointers) {
    free(pointer);
  }
  state.SetItemsProcessed(state.iterations());
  state.counters["minor_faults_per_item"] = benchmark::Counter(
      static_cast<double>(after.ru_minflt - before.ru_minflt),
      benchmark::Counter::kAvgIterations);
}
BENCHMARK(rolling)
    ->Arg(16)
    ->Arg(80)
    ->Arg(176)
    ->Arg(2048)
    ->Arg(0)
    ->Threads(1)
    ->Threads(4);

static void handoff(benchmark::State &state) {
  static struct alignas(64) {
    std::array<void *, 256> pointers{};
    std::atomic<uint64_t> phase{};
  } lanes[2];
  auto &own = lanes[state.thread_index()];
  auto &peer = lanes[1 - state.thread_index()];
  uint64_t phase = own.phase.load(std::memory_order_relaxed);
  auto synchronize = [&] {
    own.phase.store(++phase, std::memory_order_release);
    while (peer.phase.load(std::memory_order_acquire) < phase) {
    }
  };
  bool ok = true;
  struct rusage before{}, after{};
  (void)getrusage(RUSAGE_THREAD, &before);
  while (state.KeepRunningBatch(256)) {
    for (void *&pointer : own.pointers) {
      pointer = malloc(static_cast<size_t>(state.range(0)));
      ok = ok && pointer != nullptr;
      benchmark::DoNotOptimize(pointer);
    }
    synchronize();
    for (void *pointer : peer.pointers) {
      free(pointer);
    }
    synchronize(); // The peer has finished reading before we overwrite our
                   // batch.
  }
  (void)getrusage(RUSAGE_THREAD, &after);
  if (!ok) {
    state.SkipWithError("allocation failed");
  }
  state.SetItemsProcessed(state.iterations());
  state.counters["minor_faults_per_item"] = benchmark::Counter(
      static_cast<double>(after.ru_minflt - before.ru_minflt),
      benchmark::Counter::kAvgIterations);
}
BENCHMARK(handoff)->Arg(16)->Arg(2176)->Threads(2);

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
