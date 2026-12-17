//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include <nbench/bench.hpp>

#include <array>
#include <cstdlib>
#include <unistd.h>

// Latency of single calls: pseudorandom replacement among 4,096 live objects
// of 16 B to 4 MiB, each free and each malloc timed on its own with the tick
// counter, touching one byte per page of each new object outside the timed
// part. Run it long enough for memory freed early to be given back (seconds;
// the nbench config does), so the tail shows what an allocator does inside a
// call rather than on a thread of its own.

static size_t mixed_size(uint32_t random) {
  uint32_t kind = random % 1000;
  return kind < 700   ? 16 + random % 497
         : kind < 950 ? 512 + random % 65024
         : kind < 995 ? 65536 + random % 983040
                      : 1048576 + random % 3145728;
}

static void latency(nbench::State &state) {
  std::array<void *, 4096> live{};
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  nbench::Histogram allocations, frees, empty;
  uint32_t random = 29;
  const double rate = nbench::ticks_per_ns();
  for (int i = 0; i < 10000; ++i) { // the timer's own cost, in every sample
    uint64_t t0 = nbench::ticks();
    empty.add(nbench::ticks() - t0);
  }
  while (state.keep_running()) {
    random = random * 1664525U + 1013904223U;
    void *&slot = live[(random >> 12) % live.size()];
    size_t bytes = mixed_size(random >> 8);
    uint64_t t0 = nbench::ticks();
    free(slot);
    uint64_t t1 = nbench::ticks();
    auto *p = static_cast<char *>(malloc(bytes));
    uint64_t t2 = nbench::ticks();
    frees.add(t1 - t0);
    allocations.add(t2 - t1);
    if (p == nullptr) {
      state.fail("allocation failed");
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
  state.counter("timer_ns", static_cast<double>(empty.quantile(0.5)) / rate);
  allocations.report(state, "malloc", rate);
  frees.report(state, "free", rate);
}
NBENCH(latency, "latency");
