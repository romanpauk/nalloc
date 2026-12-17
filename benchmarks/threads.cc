//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include <nbench/bench.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <thread>
#include <vector>

// Cases where threads do different things or come and go. Each runs rounds of
// fixed work on threads of its own and times itself (wall time per round,
// summed), so the aggregate rate is operations over wall time. The argument
// is the number of threads, named so that the case is NAME/threads:N.

using Clock = std::chrono::steady_clock;

static uint32_t next(uint32_t *seed) {
  *seed = *seed * 1664525U + 1013904223U;
  return *seed >> 8;
}

// A size from 16 B to 1 KiB, most of them small, as in larson and xmalloc.
static size_t small_size(uint32_t *seed) {
  uint32_t r = next(seed);
  return 16 + (r % 8 == 0 ? r % 1009 : r % 113);
}

static uint64_t ns_since(Clock::time_point start) {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start)
          .count());
}

// Counts of one or more threads; -1 marks an event some thread lacked.
struct Tally {
  nbench::Counts counts{};
  int64_t faults = 0;
  Tally() {
    for (int i = 0; i < nbench::Counters::N; ++i) {
      counts.share[i] = 1;
    }
  }
  void add(const nbench::Counts &more, int64_t more_faults) {
    for (int i = 0; i < nbench::Counters::size(); ++i) {
      if (more.value[i] < 0 || counts.value[i] < 0) {
        if (counts.value[i] >= 0) {
          counts.error[i] = more.error[i];
        }
        counts.value[i] = -1;
      } else {
        counts.value[i] += more.value[i];
        if (more.share[i] < counts.share[i]) {
          counts.share[i] = more.share[i];
        }
      }
    }
    faults += more_faults;
  }
};

// Runs work under the calling thread's counters and adds them to tally.
template <class Work>
static void counted(nbench::Counters &counters, Tally &tally, Work work) {
  const int64_t faults = nbench::platform::minor_faults();
  counters.start();
  work();
  tally.add(counters.stop(), nbench::platform::minor_faults() - faults);
}

// Threads kept between rounds. Each opens its own counters, which count only
// the job, and adds them to its tally.
class Pool {
public:
  explicit Pool(size_t n) : tallies_(n) {
    for (size_t i = 0; i < n; ++i) {
      threads_.emplace_back([this, i] { work(i); });
    }
  }
  ~Pool() {
    stop_ = true;
    generation_.fetch_add(1, std::memory_order_release);
    generation_.notify_all();
    for (auto &thread : threads_) {
      thread.join();
    }
  }
  Pool(const Pool &) = delete;
  Pool &operator=(const Pool &) = delete;

  // Runs job(i) on every thread and waits for all of them.
  void run(std::function<void(size_t)> job) {
    job_ = std::move(job);
    done_.store(0, std::memory_order_relaxed);
    generation_.fetch_add(1, std::memory_order_release);
    generation_.notify_all();
    for (size_t d;
         (d = done_.load(std::memory_order_acquire)) < threads_.size();) {
      done_.wait(d);
    }
  }
  void report(nbench::State &state) const {
    for (const Tally &tally : tallies_) {
      state.add_counts(tally.counts, tally.faults);
    }
  }

private:
  void work(size_t i) {
    nbench::Counters counters;
    for (uint64_t seen = 0;;) {
      generation_.wait(seen, std::memory_order_acquire);
      seen = generation_.load(std::memory_order_acquire);
      if (stop_) {
        return;
      }
      counted(counters, tallies_[i], [&] { job_(i); });
      done_.fetch_add(1, std::memory_order_release);
      done_.notify_all();
    }
  }

  std::vector<std::thread> threads_;
  std::vector<Tally> tallies_;
  std::function<void(size_t)> job_;
  std::atomic<uint64_t> generation_{0};
  std::atomic<size_t> done_{0};
  std::atomic<bool> stop_{false};
};

// A single-producer, single-consumer ring of pointers; the two indices sit on
// cache lines of their own.
struct alignas(64) Index {
  std::atomic<size_t> value{0};
};
struct Ring {
  static constexpr size_t capacity = 4096;
  Index head, tail;
  void *slots[capacity];
};

static void produce(Ring &ring, uint32_t seed, size_t count) {
  size_t head = ring.head.value.load(std::memory_order_relaxed);
  for (size_t end = head + count; head < end; ++head) {
    while (head - ring.tail.value.load(std::memory_order_acquire) ==
           Ring::capacity) {
      std::this_thread::yield();
    }
    auto *p = static_cast<char *>(malloc(small_size(&seed)));
    p[0] = 1;
    ring.slots[head % Ring::capacity] = p;
    ring.head.value.store(head + 1, std::memory_order_release);
  }
}

static void consume(std::vector<Ring> &rings, size_t count) {
  for (size_t freed = 0; freed < count;) {
    size_t before = freed;
    for (Ring &ring : rings) {
      size_t tail = ring.tail.value.load(std::memory_order_relaxed);
      size_t head = ring.head.value.load(std::memory_order_acquire);
      for (; tail < head; ++tail, ++freed) {
        free(ring.slots[tail % Ring::capacity]);
      }
      ring.tail.value.store(tail, std::memory_order_release);
    }
    if (freed == before) {
      std::this_thread::yield();
    }
  }
}

// Producers allocate and write objects and pass them to one consumer, which
// frees them all: every free is remote, all of them from one thread, as in
// xmalloc-test. Threads counts the consumer. Operations are objects.
static void producer_consumer(nbench::State &state) {
  const auto threads = static_cast<size_t>(state.arg(0));
  const size_t producers = threads - 1, per_round = 1 << 16;
  std::vector<Ring> rings(producers);
  Pool pool(threads);
  uint64_t ns = 0;
  while (state.keep_running()) {
    auto start = Clock::now();
    pool.run([&](size_t i) {
      if (i == producers) {
        consume(rings, producers * per_round);
      } else {
        produce(rings[i], static_cast<uint32_t>(i) + 1, per_round);
      }
    });
    ns += ns_since(start);
  }
  pool.report(state);
  state.set_ns(ns);
  state.operations(producers * per_round);
}

// Replaces random objects of an array with new ones of random sizes.
static void replace(std::vector<void *> &array, uint32_t seed, size_t count) {
  for (size_t n = 0; n < count; ++n) {
    void *&p = array[next(&seed) % array.size()];
    free(p);
    p = malloc(small_size(&seed));
    static_cast<char *>(p)[0] = 1;
  }
}

// Each thread replaces random objects in an array of its own; every round the
// threads exit and new ones take over their arrays, so every object is freed
// by a thread other than the one that allocated it, and exited threads leave
// their memory behind, as in larson. Operations are replacements.
static void larson(nbench::State &state) {
  const auto threads = static_cast<size_t>(state.arg(0));
  const size_t slots = 1000, per_round = 20000;
  std::vector<std::vector<void *>> arrays(threads, std::vector<void *>(slots));
  uint32_t seed = 7;
  for (auto &array : arrays) {
    for (void *&p : array) {
      p = malloc(small_size(&seed));
    }
  }
  std::vector<Tally> tallies(threads);
  uint64_t ns = 0;
  while (state.keep_running()) {
    auto start = Clock::now();
    std::vector<std::thread> workers;
    for (size_t t = 0; t < threads; ++t) {
      workers.emplace_back([&, t] {
        nbench::Counters counters;
        counted(counters, tallies[t], [&] {
          replace(arrays[t], static_cast<uint32_t>(t * 7919) + seed, per_round);
        });
      });
    }
    for (auto &worker : workers) {
      worker.join();
    }
    ns += ns_since(start);
    ++seed;
  }
  for (const Tally &tally : tallies) {
    state.add_counts(tally.counts, tally.faults);
  }
  for (auto &array : arrays) {
    for (void *p : array) {
      free(p);
    }
  }
  state.set_ns(ns);
  state.operations(threads * per_round);
}

// The life of a short thread: 64 objects of mixed sizes allocated and freed,
// and 16 left for another thread to free.
static void short_life(std::array<void *, 16> &left, uint32_t seed) {
  void *batch[64];
  for (void *&p : batch) {
    p = malloc(small_size(&seed) * (seed % 4 == 0 ? 8 : 1));
  }
  for (void *p : batch) {
    free(p);
  }
  for (void *&p : left) {
    p = malloc(small_size(&seed));
  }
}

// Short-lived threads, the argument of them at once, sixteen times per round;
// the main thread frees what they left after they have exited. Operations are
// threads; hardware counters are the main thread's only, since opening them
// would dominate a thread this short.
static void thread_churn(nbench::State &state) {
  const auto threads = static_cast<size_t>(state.arg(0));
  const size_t rounds = 16;
  std::vector<std::array<void *, 16>> left(threads);
  uint64_t ns = 0;
  while (state.keep_running()) {
    auto start = Clock::now();
    for (size_t round = 0; round < rounds; ++round) {
      std::vector<std::thread> workers;
      for (size_t t = 0; t < threads; ++t) {
        workers.emplace_back(short_life, std::ref(left[t]),
                             static_cast<uint32_t>(t + round * 131));
      }
      for (auto &worker : workers) {
        worker.join();
      }
      for (auto &objects : left) {
        for (void *p : objects) {
          free(p);
        }
      }
    }
    ns += ns_since(start);
  }
  state.set_ns(ns);
  state.operations(threads * rounds);
}

// False sharing. scratch: the main thread allocates one small object per
// thread, adjacent in memory for most allocators; each thread frees its object
// and then repeatedly allocates, writes and frees one of the same size. An
// allocator that hands back the freed object or its neighbours makes threads
// write one cache line. thrash: the same without the objects from the main
// thread, so only the allocator's own placement can share lines. Operations
// are allocate/write/free cycles.
template <bool scratch> static void false_sharing(nbench::State &state) {
  const auto threads = static_cast<size_t>(state.arg(0));
  const size_t cycles = 2000, writes = 500, size = 8;
  std::vector<void *> handed(threads);
  Pool pool(threads);
  uint64_t ns = 0;
  while (state.keep_running()) {
    for (void *&p : handed) {
      p = scratch ? malloc(size) : nullptr;
    }
    auto start = Clock::now();
    pool.run([&](size_t i) {
      free(handed[i]);
      for (size_t c = 0; c < cycles; ++c) {
        auto *p = static_cast<volatile char *>(malloc(size));
        for (size_t w = 0; w < writes; ++w) {
          p[w % size] = static_cast<char>(w);
        }
        free(const_cast<char *>(p));
      }
    });
    ns += ns_since(start);
  }
  pool.report(state);
  state.set_ns(ns);
  state.operations(threads * cycles);
}

static const nbench::arg_names counted_threads{"threads"};
static const nbench::args two_up{{2}, {4}, {8}, {16}, {32}, {64}};
static const nbench::args one_up{{1}, {2}, {4}, {8}, {16}, {32}, {64}};

NBENCH(producer_consumer, "producer_consumer", two_up, counted_threads);
NBENCH(larson, "larson", one_up, counted_threads);
NBENCH(thread_churn, "thread_churn", one_up, counted_threads);
NBENCH(false_sharing<true>, "false_sharing/scratch", one_up, counted_threads);
NBENCH(false_sharing<false>, "false_sharing/thrash", one_up, counted_threads);
