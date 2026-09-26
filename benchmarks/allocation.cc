#include "measure.h"
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <thread>
#include <unistd.h>

// One size, or a cycle of sizes, allocated and freed by one thread: the local
// fast paths and the API variants. Operations are allocate/free pairs.

enum class Pattern {
  local,
  touched,
  phase,
  resize,
  shrink,
  calloc,
  aligned,
  usable
};

static void touch(void *pointer, size_t bytes, size_t page) {
  auto *data = static_cast<unsigned char *>(pointer);
  for (size_t offset = 0; offset < bytes; offset += page) {
    data[offset] = 73;
  }
  data[bytes - 1] = 73;
}

// Allocates one object the pattern's way and does with it what the pattern
// does; NULL if an allocation failed.
static void *get(Pattern pattern, size_t bytes, size_t alignment, size_t page,
                 size_t *capacity) {
  if (pattern == Pattern::calloc) {
    return calloc(1, bytes);
  }
  if (pattern == Pattern::aligned) {
    return aligned_alloc(alignment, bytes);
  }
  void *pointer = malloc(bytes);
  if (pointer == nullptr || pattern == Pattern::local ||
      pattern == Pattern::phase) {
    return pointer;
  }
  if (pattern == Pattern::usable) {
    *capacity += malloc_usable_size(pointer);
    return pointer;
  }
  touch(pointer, bytes, page);
  if (pattern == Pattern::touched) {
    return pointer;
  }
  void *next =
      realloc(pointer, pattern == Pattern::resize ? bytes * 2 + 1 : bytes / 2);
  if (next == nullptr) {
    free(pointer);
  }
  return next;
}

// Arguments: size, batch, and for aligned the alignment.
static void allocation(benchmark::State &state, Pattern pattern) {
  const auto size = static_cast<size_t>(state.range(0));
  const auto batch = static_cast<size_t>(state.range(1));
  const auto alignment =
      state.range(2) > 0 ? static_cast<size_t>(state.range(2)) : 16;
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  std::array<void *, 256> pointers{};
  const size_t sizes[] = {16, 80, 176, 2048, 2176, 8193, 65537};
  size_t phase = 0, capacity = 0;
  bool ok = true;
  Measure measure(state);
  while (
      state.KeepRunningBatch(static_cast<benchmark::IterationCount>(batch))) {
    size_t bytes = pattern == Pattern::phase ? sizes[phase++ % 7U] : size;
    for (size_t i = 0; i < batch && ok; ++i) {
      pointers[i] = get(pattern, bytes, alignment, page, &capacity);
      ok = pointers[i] != nullptr;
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
  benchmark::DoNotOptimize(capacity);
  state.SetItemsProcessed(state.iterations());
}

// Thread counts for the cases that scale: one to twice the host's threads.
static void sweep(benchmark::Benchmark *b) {
  b->ThreadRange(1, 64)->UseRealTime();
}

BENCHMARK_CAPTURE(allocation, local, Pattern::local)
    ->Args({16, 1})
    ->Args({176, 64})
    ->Args({8192, 64})
    ->Args({1000000, 16})
    ->Args({2097152, 1})
    ->Args({4000000, 1});
BENCHMARK_CAPTURE(allocation, local, Pattern::local)
    ->Args({16, 64})
    ->Args({2176, 64})
    ->Args({65537, 16})
    ->Apply(sweep);
BENCHMARK_CAPTURE(allocation, small, Pattern::local)
    ->ArgsProduct({{16,  32,  48,  64,   80,   96,   112,  128,
                    160, 192, 224, 256,  320,  384,  448,  512,
                    640, 768, 896, 1024, 1280, 1536, 1792, 2048},
                   {64}});
BENCHMARK_CAPTURE(allocation, touched, Pattern::touched)
    ->Args({16, 64})
    ->Args({2176, 64})
    ->Args({65537, 16})
    ->Args({2097152, 1});
BENCHMARK_CAPTURE(allocation, touched, Pattern::touched)
    ->Args({176, 64})
    ->Apply(sweep);
BENCHMARK_CAPTURE(allocation, phase, Pattern::phase)->Args({0, 64});
BENCHMARK_CAPTURE(allocation, resize, Pattern::resize)
    ->Args({17, 64})
    ->Args({2177, 64})
    ->Args({65537, 16})
    ->Args({1048577, 4});
BENCHMARK_CAPTURE(allocation, shrink, Pattern::shrink)
    ->Args({4096, 64})
    ->Args({1048576, 4});
BENCHMARK_CAPTURE(allocation, calloc, Pattern::calloc)
    ->Args({64, 64})
    ->Args({4096, 64})
    ->Args({1048576, 4});
BENCHMARK_CAPTURE(allocation, aligned, Pattern::aligned)
    ->Args({64, 64, 64})
    ->Args({4096, 64, 4096})
    ->Args({2097152, 4, 2097152});
BENCHMARK_CAPTURE(allocation, usable, Pattern::usable)->Args({176, 64});

// Pseudorandom replacement among 256 live objects, touching each new one.
// Size 0 mixes 16 B through 256 KiB. The objects are allocated and touched
// before timing starts, so a short run measures replacement, not the fill.
static void rolling(benchmark::State &state) {
  const auto size = static_cast<size_t>(state.range(0));
  std::array<void *, 256> pointers{};
  const size_t sizes[] = {16, 80, 176, 2048, 2176, 8193, 65537, 262145};
  uint32_t random = 17 + static_cast<uint32_t>(state.thread_index());
  auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  for (size_t i = 0; i < pointers.size(); ++i) {
    size_t bytes = size == 0 ? sizes[i % 8] : size;
    pointers[i] = malloc(bytes);
    if (pointers[i] != nullptr) {
      touch(pointers[i], bytes, page);
    }
  }
  Measure measure(state);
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
  for (void *pointer : pointers) {
    free(pointer);
  }
  state.SetItemsProcessed(state.iterations());
}
BENCHMARK(rolling)->Arg(176)->Arg(2048);
BENCHMARK(rolling)->Arg(16)->Arg(0)->Apply(sweep);

// Two threads allocate batches of 256 and free the peer's batch. Two
// release/acquire rendezvous per batch keep a batch from being reused early;
// their cost is included.
static void handoff(benchmark::State &state) {
  static struct alignas(64) {
    std::array<void *, 256> pointers{};
    std::atomic<uint64_t> phase{};
  } lanes[2];
  auto &own = lanes[state.thread_index()];
  auto &peer = lanes[1 - state.thread_index()];
  uint64_t phase = own.phase.load(std::memory_order_relaxed);
  auto synchronize = [&] { // yields when the peer is late, which it is when
                           // the host stopped it, rather than spin a time slice
    own.phase.store(++phase, std::memory_order_release);
    for (int spins = 0; peer.phase.load(std::memory_order_acquire) < phase;) {
      if (++spins > 1000) {
        std::this_thread::yield();
      }
    }
  };
  bool ok = true;
  Measure measure(state);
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
    synchronize(); // the peer has finished reading before we overwrite ours
  }
  if (!ok) {
    state.SkipWithError("allocation failed");
  }
  state.SetItemsProcessed(state.iterations());
}
BENCHMARK(handoff)
    ->Arg(16)
    ->Arg(176)
    ->Arg(2176)
    ->Arg(65537)
    ->Threads(2)
    ->UseRealTime();
