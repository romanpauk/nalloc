//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include <nbench/bench.hpp>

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

// Arguments: size, batch, and for aligned the alignment. An iteration is a
// batch.
template <Pattern pattern> static void allocation(nbench::State &state) {
  const auto size = static_cast<size_t>(state.arg(0));
  const auto batch = static_cast<size_t>(state.arg(1));
  const auto alignment =
      state.arg(2) > 0 ? static_cast<size_t>(state.arg(2)) : 16;
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  std::array<void *, 256> pointers{};
  const size_t sizes[] = {16, 80, 176, 2048, 2176, 8193, 65537};
  size_t phase = 0, capacity = 0;
  bool ok = true;
  while (state.keep_running()) {
    size_t bytes = pattern == Pattern::phase ? sizes[phase++ % 7U] : size;
    for (size_t i = 0; i < batch && ok; ++i) {
      pointers[i] = get(pattern, bytes, alignment, page, &capacity);
      ok = pointers[i] != nullptr;
      nbench::keep(pointers[i]);
    }
    nbench::clobber();
    for (size_t i = 0; i < batch; ++i) {
      free(pointers[i]);
      pointers[i] = nullptr;
    }
    if (!ok) {
      state.fail("allocation failed");
      break;
    }
  }
  nbench::keep(capacity);
  state.operations(batch);
}

// Thread counts for the cases that scale: one to twice the host's threads.
static const nbench::threads sweep{1, 2, 4, 8, 16, 32, 64};

NBENCH(allocation<Pattern::local>, "allocation/local",
       nbench::args{{16, 1},
                    {176, 64},
                    {8192, 64},
                    {1000000, 16},
                    {2097152, 1},
                    {4000000, 1}});
NBENCH(allocation<Pattern::local>, "allocation/local",
       nbench::args{{16, 64}, {2176, 64}, {65537, 16}}, sweep);
NBENCH(allocation<Pattern::local>, "allocation/small",
       nbench::args{{16, 64},   {32, 64},   {48, 64},   {64, 64},  {80, 64},
                    {96, 64},   {112, 64},  {128, 64},  {160, 64}, {192, 64},
                    {224, 64},  {256, 64},  {320, 64},  {384, 64}, {448, 64},
                    {512, 64},  {640, 64},  {768, 64},  {896, 64}, {1024, 64},
                    {1280, 64}, {1536, 64}, {1792, 64}, {2048, 64}});
NBENCH(allocation<Pattern::touched>, "allocation/touched",
       nbench::args{{16, 64}, {2176, 64}, {65537, 16}, {2097152, 1}});
NBENCH(allocation<Pattern::touched>, "allocation/touched",
       nbench::args{{176, 64}}, sweep);
NBENCH(allocation<Pattern::phase>, "allocation/phase", nbench::args{{0, 64}});
NBENCH(allocation<Pattern::resize>, "allocation/resize",
       nbench::args{{17, 64}, {2177, 64}, {65537, 16}, {1048577, 4}});
NBENCH(allocation<Pattern::shrink>, "allocation/shrink",
       nbench::args{{4096, 64}, {1048576, 4}});
NBENCH(allocation<Pattern::calloc>, "allocation/calloc",
       nbench::args{{64, 64}, {4096, 64}, {1048576, 4}});
NBENCH(allocation<Pattern::aligned>, "allocation/aligned",
       nbench::args{{64, 64, 64}, {4096, 64, 4096}, {2097152, 4, 2097152}});
NBENCH(allocation<Pattern::usable>, "allocation/usable",
       nbench::args{{176, 64}});

// Pseudorandom replacement among 256 live objects, touching each new one.
// Size 0 mixes 16 B through 256 KiB. The objects are allocated and touched
// before timing starts, so a short run measures replacement, not the fill.
static void rolling(nbench::State &state) {
  const auto size = static_cast<size_t>(state.arg(0));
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
  while (state.keep_running()) {
    random = random * 1664525U + 1013904223U;
    void *&pointer = pointers[(random >> 16U) % pointers.size()];
    free(pointer);
    size_t bytes = size == 0 ? sizes[(random >> 24U) % 8U] : size;
    pointer = malloc(bytes);
    if (pointer == nullptr) {
      state.fail("allocation failed");
      break;
    }
    touch(pointer, bytes, page);
    nbench::keep(pointer);
  }
  for (void *pointer : pointers) {
    free(pointer);
  }
}
NBENCH(rolling, "rolling", nbench::args{{176}, {2048}});
NBENCH(rolling, "rolling", nbench::args{{16}, {0}}, sweep);

// Two threads allocate batches of 256 and free the peer's batch. Two
// release/acquire rendezvous per batch keep a batch from being reused early;
// their cost is included. An iteration is a batch.
static void handoff(nbench::State &state) {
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
  while (state.keep_running()) {
    for (void *&pointer : own.pointers) {
      pointer = malloc(static_cast<size_t>(state.arg(0)));
      ok = ok && pointer != nullptr;
      nbench::keep(pointer);
    }
    synchronize();
    for (void *pointer : peer.pointers) {
      free(pointer);
    }
    synchronize(); // the peer has finished reading before we overwrite ours
  }
  if (!ok) {
    state.fail("allocation failed");
  }
  state.operations(256);
}
NBENCH(handoff, "handoff", nbench::args{{16}, {176}, {2176}, {65537}},
       nbench::threads{2});
