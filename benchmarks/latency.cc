#include "measure.h"
#include <array>
#include <chrono>
#include <cstdlib>
#include <thread>
#if defined(__x86_64__)
#include <x86intrin.h>
#endif

// Latency of single calls: pseudorandom replacement among 4,096 live objects
// of 16 B to 4 MiB, each free and each malloc timed on its own, touching one
// byte per page of each new object outside the timed part. Run it long enough
// for memory freed early to be given back (seconds; run.py does), so the tail
// shows what an allocator does inside a call rather than on a thread of its
// own.

static inline uint64_t ticks() {
#if defined(__x86_64__)
  return __rdtsc();
#elif defined(__aarch64__)
  uint64_t value;
  asm volatile("mrs %0, cntvct_el0" : "=r"(value));
  return value;
#else
  return static_cast<uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

static double ticks_per_ns() {
  static const double rate = [] {
    auto start = std::chrono::steady_clock::now();
    uint64_t first = ticks();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    uint64_t last = ticks();
    auto ns = std::chrono::duration<double, std::nano>(
                  std::chrono::steady_clock::now() - start)
                  .count();
    return static_cast<double>(last - first) / ns;
  }();
  return rate;
}

// Buckets of eight per power of two: within 12.5% of the value.
class Histogram {
public:
  void add(uint64_t value) {
    ++buckets[bucket(value)];
    max = value > max ? value : max;
    ++count;
  }
  // The upper bound of the bucket that holds quantile q.
  uint64_t quantile(double q) const {
    auto rank = static_cast<uint64_t>(q * static_cast<double>(count));
    uint64_t seen = 0;
    for (size_t b = 0; b < buckets.size(); ++b) {
      seen += buckets[b];
      if (seen > rank) {
        return upper(b) < max ? upper(b) : max;
      }
    }
    return max;
  }
  uint64_t maximum() const { return max; }

private:
  static size_t bucket(uint64_t value) {
    if (value < 8) {
      return value;
    }
    unsigned top = 63U - static_cast<unsigned>(__builtin_clzll(value));
    return (top - 2) * 8 + ((value >> (top - 3)) & 7);
  }
  static uint64_t upper(size_t b) {
    if (b < 8) {
      return b;
    }
    unsigned top = static_cast<unsigned>(b / 8) + 2;
    return ((8 + (b & 7) + 1) << (top - 3)) - 1;
  }
  std::array<uint64_t, 512> buckets{};
  uint64_t max = 0, count = 0;
};

static size_t mixed_size(uint32_t random) {
  uint32_t kind = random % 1000;
  return kind < 700   ? 16 + random % 497
         : kind < 950 ? 512 + random % 65024
         : kind < 995 ? 65536 + random % 983040
                      : 1048576 + random % 3145728;
}

static void latency(benchmark::State &state) {
  std::array<void *, 4096> live{};
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  Histogram allocations, frees;
  uint32_t random = 29;
  const double rate = ticks_per_ns();
  Histogram empty; // the timer's own cost, included in every sample
  for (int i = 0; i < 10000; ++i) {
    uint64_t t0 = ticks();
    empty.add(ticks() - t0);
  }
  Measure measure(state);
  while (state.KeepRunning()) {
    random = random * 1664525U + 1013904223U;
    void *&slot = live[(random >> 12) % live.size()];
    size_t bytes = mixed_size(random >> 8);
    uint64_t t0 = ticks();
    free(slot);
    uint64_t t1 = ticks();
    auto *p = static_cast<char *>(malloc(bytes));
    uint64_t t2 = ticks();
    frees.add(t1 - t0);
    allocations.add(t2 - t1);
    if (p == nullptr) {
      state.SkipWithError("allocation failed");
      break;
    }
    for (size_t offset = 0; offset < bytes; offset += page) {
      p[offset] = 1;
    }
    slot = p;
  }
  for (void *p : live) {
    free(p);
  }
  auto ns = [&](uint64_t value) { return static_cast<double>(value) / rate; };
  state.counters["timer_ns"] = ns(empty.quantile(0.5));
  for (auto [name, histogram] :
       {std::pair{"malloc", &allocations}, std::pair{"free", &frees}}) {
    std::string prefix = name;
    state.counters[prefix + "_p50_ns"] = ns(histogram->quantile(0.5));
    state.counters[prefix + "_p99_ns"] = ns(histogram->quantile(0.99));
    state.counters[prefix + "_p999_ns"] = ns(histogram->quantile(0.999));
    state.counters[prefix + "_p9999_ns"] = ns(histogram->quantile(0.9999));
    state.counters[prefix + "_max_ns"] = ns(histogram->maximum());
  }
  state.SetItemsProcessed(state.iterations());
}
BENCHMARK(latency); // run.py gives it seconds, not the default
