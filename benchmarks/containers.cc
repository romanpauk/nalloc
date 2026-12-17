//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include <nbench/bench.hpp>

#include <cstdint>
#include <list>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Standard containers through operator new and delete, which call the standard
// allocation functions: the allocator is selected by the environment. Time and
// counters are per element. Every thread owns its containers.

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
template <class T> static void fill_and_drain(nbench::State &state) {
  auto keys = random_keys(static_cast<size_t>(state.arg(0)),
                          static_cast<uint64_t>(state.thread_index()));
  while (state.keep_running()) {
    T container;
    for (uint32_t key : keys) {
      add(container, key);
    }
    nbench::keep(container.size());
    for (uint32_t key : keys) {
      remove(container, key);
    }
  }
  state.operations(keys.size());
}

// A container of steady size where each step erases the oldest key and inserts
// a new one: nodes are freed and allocated in an interleaved order.
template <class T> static void rolling(nbench::State &state) {
  const size_t count = static_cast<size_t>(state.arg(0));
  auto keys =
      random_keys(count * 2, static_cast<uint64_t>(state.thread_index()));
  T container;
  for (size_t i = 0; i < count; ++i) {
    add(container, keys[i]);
  }
  size_t oldest = 0, next = count;
  while (state.keep_running()) {
    remove(container, keys[oldest]);
    add(container, keys[next]);
    oldest = (oldest + 1) % keys.size();
    next = (next + 1) % keys.size();
  }
}

// Maps to strings too long for the small-string buffer: two allocations per
// element of different sizes, and rehashing that allocates large bucket arrays.
static void map_of_strings(nbench::State &state) {
  auto keys = random_keys(static_cast<size_t>(state.arg(0)), 7);
  while (state.keep_running()) {
    std::unordered_map<uint32_t, std::string> map;
    for (uint32_t key : keys) {
      map.emplace(key, std::string(24 + key % 40, 'x'));
    }
    nbench::keep(map.size());
  }
  state.operations(keys.size());
}

// Vectors that grow one push at a time, many of them, freed together.
static void vectors_growing(nbench::State &state) {
  const size_t count = static_cast<size_t>(state.arg(0));
  while (state.keep_running()) {
    std::vector<std::vector<uint32_t>> lists(64);
    for (size_t i = 0; i < count; ++i) {
      lists[i % lists.size()].push_back(static_cast<uint32_t>(i));
    }
    nbench::keep(lists.data());
  }
  state.operations(count);
}

using list_t = std::list<uint32_t>;
using set_t = std::set<uint32_t>;
using unordered_t = std::unordered_set<uint32_t>;

// 1 Ki to 128 Ki elements by fours, and the largest on four threads.
static const nbench::args sizes{
    {1 << 10}, {1 << 12}, {1 << 14}, {1 << 16}, {1 << 17}};
static const nbench::args largest{{1 << 17}};
static const nbench::threads four{4};

// The cases of one container: every size on one thread, the largest on four.
template <void (*function)(nbench::State &)> struct Cases {
  nbench::Case one, threads;
  explicit Cases(const char *name)
      : one(function, name, sizes), threads(function, name, largest, four) {}
};
static Cases<fill_and_drain<list_t>> fill_list("fill_and_drain<list_t>");
static Cases<fill_and_drain<set_t>> fill_set("fill_and_drain<set_t>");
static Cases<fill_and_drain<unordered_t>>
    fill_unordered("fill_and_drain<unordered_t>");
static Cases<rolling<list_t>> rolling_list("rolling<list_t>");
static Cases<rolling<set_t>> rolling_set("rolling<set_t>");
static Cases<rolling<unordered_t>> rolling_unordered("rolling<unordered_t>");
NBENCH(map_of_strings, "map_of_strings", sizes);
NBENCH(vectors_growing, "vectors_growing", nbench::args{{1 << 10}, {1 << 20}});
