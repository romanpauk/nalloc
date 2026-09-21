#include "../experiments/binding.h"
#include <benchmark/benchmark.h>
#include <cstdint>
#include <list>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Standard containers through operator new and delete, which call the standard
// allocation functions: the allocator is selected by the environment, as for
// malloc_bench. Time is per element. Every thread owns its containers.

static std::vector<uint32_t> random_keys(size_t count, uint64_t seed) {
  std::vector<uint32_t> keys(count);
  for (uint32_t &key : keys) {
    seed += 0x9E3779B97F4A7C15ULL;
    uint64_t z = seed;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    key = static_cast<uint32_t>(z >> 32);
  }
  return keys;
}

template <class T> static void add(T &container, uint32_t key) {
  if constexpr (std::is_same_v<T, std::list<uint32_t>>) {
    container.push_back(key);
  } else {
    container.insert(key);
  }
}

template <class T> static void remove(T &container, uint32_t key) {
  if constexpr (std::is_same_v<T, std::list<uint32_t>>) {
    container.pop_front();
  } else {
    container.erase(key);
  }
}

// Insert every key, then erase them in the same order: a burst of allocations
// followed by a burst of frees in another order than the allocations.
template <class T> static void fill_and_drain(benchmark::State &state) {
  auto keys = random_keys(static_cast<size_t>(state.range(0)),
                          static_cast<uint64_t>(state.thread_index()));
  for (auto _ : state) {
    T container;
    for (uint32_t key : keys) {
      add(container, key);
    }
    benchmark::DoNotOptimize(container.size());
    for (uint32_t key : keys) {
      remove(container, key);
    }
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<int64_t>(keys.size()));
}

// A container of steady size where each step erases the oldest key and inserts
// a new one: nodes are freed and allocated in an interleaved order.
template <class T> static void rolling(benchmark::State &state) {
  const size_t count = static_cast<size_t>(state.range(0));
  auto keys =
      random_keys(count * 2, static_cast<uint64_t>(state.thread_index()));
  T container;
  for (size_t i = 0; i < count; ++i) {
    add(container, keys[i]);
  }
  size_t oldest = 0, next = count;
  for (auto _ : state) {
    remove(container, keys[oldest]);
    add(container, keys[next]);
    oldest = (oldest + 1) % keys.size();
    next = (next + 1) % keys.size();
  }
  state.SetItemsProcessed(state.iterations());
}

// Maps to strings too long for the small-string buffer: two allocations per
// element of different sizes, and rehashing that allocates large bucket arrays.
static void map_of_strings(benchmark::State &state) {
  auto keys = random_keys(static_cast<size_t>(state.range(0)), 7);
  for (auto _ : state) {
    std::unordered_map<uint32_t, std::string> map;
    for (uint32_t key : keys) {
      map.emplace(key, std::string(24 + key % 40, 'x'));
    }
    benchmark::DoNotOptimize(map.size());
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<int64_t>(keys.size()));
}

// Vectors that grow one push at a time, many of them, freed together.
static void vectors_growing(benchmark::State &state) {
  const size_t count = static_cast<size_t>(state.range(0));
  for (auto _ : state) {
    std::vector<std::vector<uint32_t>> lists(64);
    for (size_t i = 0; i < count; ++i) {
      lists[i % lists.size()].push_back(static_cast<uint32_t>(i));
    }
    benchmark::DoNotOptimize(lists.data());
  }
  state.SetItemsProcessed(state.iterations() * static_cast<int64_t>(count));
}

#define CONTAINERS(name, function)                                             \
  BENCHMARK_TEMPLATE(function, name)->Arg(1 << 10)->Arg(1 << 17);              \
  BENCHMARK_TEMPLATE(function, name)->Arg(1 << 17)->Threads(4)

using list_t = std::list<uint32_t>;
using set_t = std::set<uint32_t>;
using unordered_t = std::unordered_set<uint32_t>;
CONTAINERS(list_t, fill_and_drain);
CONTAINERS(set_t, fill_and_drain);
CONTAINERS(unordered_t, fill_and_drain);
CONTAINERS(list_t, rolling);
CONTAINERS(set_t, rolling);
CONTAINERS(unordered_t, rolling);
BENCHMARK(map_of_strings)->Arg(1 << 10)->Arg(1 << 17);
BENCHMARK(vectors_growing)->Arg(1 << 10)->Arg(1 << 20);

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
