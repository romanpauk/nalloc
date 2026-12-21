//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

// A model-based random tester for the explicit-heap API. One input is the life
// of one or two small heaps: its bytes pick the heap sizes, the mode and a
// sequence of operations. Every result is checked against a model of the live
// blocks and against the contract in nalloc/nalloc.h, and any violation fails
// the run.
// The same entry point is driven by libFuzzer (NALLOC_FUZZER) and by the seeded
// generator in main.
//
// In the threaded mode, workers run scripts cut from the input while main runs
// its own operations. Each thread has a model of the blocks it holds; blocks
// move between threads through a hand-off queue, so that their frees are
// remote, and exiting workers leave theirs for main or the queue, so that frees
// reach abandoned spans. A quiesce joins every worker and checks that main,
// alone, gets the whole heap back; a barrier checks the same with the workers
// alive, after they collect. A profile biases how the bytes decode:
//
// - mixed: two to four workers on short scripts, every operation.
// - pressure: heaps of 1 to 4 MiB that two to eight workers fill toward 70 to
//   98% of their largest request, or until their requests fail, and keep
//   full with frees, hand-offs and reallocs.
// - churn: up to 16 workers at once and hundreds per input, each living a few
//   operations; some only free what others allocated, some detach and register
//   again, some exit holding blocks.
//
// Interleavings are not in the input: a failure saves the input to replay it
// many times.

#include <algorithm>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

extern "C" {
#include <nalloc/nalloc.h>
}

// The geometry the sizes are drawn around; see docs/design.md.
static constexpr size_t BLOCK = 65536;
static constexpr size_t MIB = size_t{1} << 20;
static constexpr size_t GIB = size_t{1} << 30;
static constexpr size_t MAX_ALIGNMENT = size_t{1} << 30;
// Live blocks at most; allocations beyond it become frees.
#ifdef NALLOC_FUZZER
static constexpr size_t MAX_LIVE = 512;
#else
static constexpr size_t MAX_LIVE = 4096;
#endif
// Blocks up to FULL bytes are filled and checked entirely; larger ones only in
// their first and last EDGE bytes and PROBE bytes of every PAGE, and blocks
// above PROBED only in SPREAD pages across them, so that a block of gigabytes
// does not become resident; with huge pages a touched page is 2 MiB.
#ifdef NALLOC_FUZZER
static constexpr size_t FULL = 1024;
static constexpr size_t EDGE = 512;
#else
static constexpr size_t FULL = 64 * 1024;
static constexpr size_t EDGE = 4096;
#endif
static constexpr size_t PROBED = 256 * 1024;
static constexpr size_t PAGE = 4096;
static constexpr size_t PROBE = 8;
static constexpr size_t SPREAD = 16;
// Heaps above BIG_HEAP bytes run with a retention delay of SIZE_MAX: the purge
// check scans the blocks below `top`, which a request of the calibrated size
// raises to millions in a heap of terabytes, and it runs after every free that
// comes a quarter delay after the last check.
static constexpr size_t BIG_HEAP = size_t{1} << 30;
// Untouched allocations charge Windows commit. Keep the probes bounded so
// the whole-heap check does not depend on the machine's available commit.
#ifdef _WIN32
static constexpr size_t PROBE_LIMIT = 256 * MIB;
#else
static constexpr size_t PROBE_LIMIT = SIZE_MAX;
#endif
// A calloc of more than ZEROED bytes first gives the free blocks back, since
// the heap zeroes blocks that were freed and are still resident with stores
// (design.md, Limits). Blocks that another thread frees in between would be
// zeroed too, so with other threads it becomes an alloc.
static constexpr size_t ZEROED = size_t{16} << 20;
// A realloc that grows a block above COPIED bytes becomes a free; a move would
// copy, and make resident, the whole old capacity.
static constexpr size_t COPIED = size_t{64} << 20;

// The threaded mode: workers at most at once, and in the pressure profile; the
// spawns per input of the churn profile, BUDGET_BASE + [0, BUDGET_RANGE) *
// BUDGET_STEP; the operations a worker lives at most, in the churn profile and,
// 32 + [0, 256) * PRESSURE_STEP, in the pressure profile; and the input bytes
// of a mixed worker's script per unit of its length byte. libFuzzer runs
// thousands of inputs, so under it all of them are smaller.
#ifdef NALLOC_FUZZER
static constexpr size_t MAX_WORKERS = 4;
static constexpr size_t PRESSURE_WORKERS = 4;
static constexpr size_t BUDGET_BASE = 4;
static constexpr size_t BUDGET_RANGE = 21;
static constexpr size_t BUDGET_STEP = 1;
static constexpr size_t CHURN_LIFE = 16;
static constexpr size_t PRESSURE_STEP = 1;
static constexpr size_t SEGMENT = 1;
#else
static constexpr size_t MAX_WORKERS = 16;
static constexpr size_t PRESSURE_WORKERS = 8;
static constexpr size_t BUDGET_BASE = 16;
static constexpr size_t BUDGET_RANGE = 256;
static constexpr size_t BUDGET_STEP = 2;
static constexpr size_t CHURN_LIFE = 64;
static constexpr size_t PRESSURE_STEP = 4;
static constexpr size_t SEGMENT = 4;
#endif
static constexpr size_t MIXED_WORKERS = 4;

// Where a failure came from, for the report. The run is -1 for a replayed file.
static uint64_t g_seed;
static long g_run = -1;
static const char *g_file;
static const uint8_t *g_input;
static size_t g_input_size;

// Writes an input to a file.
[[maybe_unused]] static bool save(const char *path, const uint8_t *data,
                                  size_t size) {
  FILE *file = fopen(path, "wb");
  if (file == nullptr) {
    return false;
  }
  bool written = fwrite(data, 1, size, file) == size;
  return fclose(file) == 0 && written;
}

// Saves the failed input for replay. libFuzzer saves it on abort itself.
[[noreturn]] static void die() {
#ifndef NALLOC_FUZZER
  const char *path = std::getenv("NALLOC_MODEL_FAILURE");
  path = path != nullptr ? path : "build/scratch/model-failure.bin";
  if (save(path, g_input, g_input_size)) {
    fprintf(stderr, "model: input saved to %s\n", path);
  } else {
    fprintf(stderr, "model: cannot save the input to %s\n", path);
  }
#endif
#if defined(_WIN32) && !defined(NALLOC_FUZZER)
  // The Debug CRT can turn abort into a modal dialog.
  std::fflush(stderr);
  std::_Exit(EXIT_FAILURE);
#else
  std::abort();
#endif
}

struct Block {
  size_t requested;
  size_t usable;
  uint8_t seed;
  // The heap it came from, of the input's one or two.
  uint8_t heap;
};
using Entry = std::pair<char *, Block>;

enum class Op : uint8_t {
  Alloc,
  Aligned,
  Calloc,
  Realloc,
  ReallocNull,
  Free,
  FreeNull,
  Usable,
  UsableNull,
  Collect,
  Retain,
  Detach,
  Reset,
  Quiesce,
  Barrier,
  HandOff,
  Take,
  Yield,
  Spawn,
  Park,
  Exit,
};

static const char *const OP_NAMES[] = {
    "alloc",    "aligned_alloc", "calloc", "realloc",      "realloc(NULL)",
    "free",     "free(NULL)",    "usable", "usable(NULL)", "collect",
    "retain",   "detach",        "reset",  "quiesce",      "barrier",
    "hand-off", "take",          "yield",  "spawn",        "park",
    "exit"};

static constexpr Op MAIN_OPS[16] = {
    Op::Alloc,   Op::Alloc,   Op::Alloc,       Op::Alloc,
    Op::Aligned, Op::Aligned, Op::Calloc,      Op::Calloc,
    Op::Realloc, Op::Realloc, Op::ReallocNull, Op::Free,
    Op::Free,    Op::Free,    Op::Free,        Op::Usable};
// Operations that are rare: opcodes below 32.
static constexpr Op RARE_OPS[16] = {
    Op::Collect,    Op::Retain,     Op::Detach,  Op::FreeNull,
    Op::UsableNull, Op::Collect,    Op::Retain,  Op::Reset,
    Op::Quiesce,    Op::Detach,     Op::Barrier, Op::Retain,
    Op::FreeNull,   Op::UsableNull, Op::Detach,  Op::Free};

// Operations between threads, in the threaded mode only: opcodes 32 to 63.
static constexpr Op THREAD_OPS[16] = {
    Op::HandOff, Op::Take, Op::HandOff, Op::Take,  Op::HandOff, Op::Take,
    Op::HandOff, Op::Take, Op::Yield,   Op::Yield, Op::Yield,   Op::Spawn,
    Op::Spawn,   Op::Park, Op::Exit,    Op::Detach};

static Op decode_op(uint8_t byte, bool threaded) {
  if (byte < 32) {
    return RARE_OPS[byte & 15];
  }
  return threaded && byte < 64 ? THREAD_OPS[byte & 15] : MAIN_OPS[byte & 15];
}

// The pressure profile below its target, and at or above it.
static constexpr Op FILL_OPS[16] = {
    Op::Alloc,   Op::Alloc,       Op::Alloc, Op::Alloc, Op::Alloc,  Op::Alloc,
    Op::Alloc,   Op::Alloc,       Op::Alloc, Op::Alloc, Op::Calloc, Op::Aligned,
    Op::Realloc, Op::ReallocNull, Op::Free,  Op::Usable};
static constexpr Op HOVER_OPS[16] = {
    Op::Free,    Op::Free,        Op::Free,    Op::Free,  Op::Free,  Op::Free,
    Op::Realloc, Op::Realloc,     Op::Realloc, Op::Alloc, Op::Alloc, Op::Calloc,
    Op::Aligned, Op::ReallocNull, Op::Usable,  Op::Yield};
// The churn profile, and its threads that only free.
static constexpr Op CHURN_OPS[16] = {
    Op::Alloc,   Op::Alloc,       Op::Alloc, Op::Alloc, Op::Calloc, Op::Aligned,
    Op::Realloc, Op::ReallocNull, Op::Free,  Op::Free,  Op::Free,   Op::Free,
    Op::Usable,  Op::Yield,       Op::Yield, Op::Take};
static constexpr Op FREE_OPS[16] = {
    Op::Take,   Op::Take,   Op::Take,  Op::Take,    Op::Take, Op::Take,
    Op::Free,   Op::Free,   Op::Free,  Op::Free,    Op::Free, Op::Free,
    Op::Usable, Op::Usable, Op::Yield, Op::FreeNull};

enum class Profile : uint8_t { Mixed, Pressure, Churn };
static const char *const PROFILE_NAMES[] = {"mixed", "pressure", "churn"};

// What a worker of the churn profile does.
enum class Kind : uint8_t { Normal, FreeOnly, Detacher };

// How a worker lives: operations at most, its kind, and whether it exits
// holding its blocks or frees them first.
struct Plan {
  size_t lifetime = SIZE_MAX;
  Kind kind = Kind::Normal;
  bool holds = true;
};

// The bytes of one input; zeros after the end, or, wrapped, the input again.
struct Reader {
  const uint8_t *data;
  size_t size;
  size_t pos = 0;
  bool wrap = false;
  bool empty() const { return !wrap && pos >= size; }
  uint8_t next() {
    if (pos >= size && wrap) {
      pos = 0;
    }
    return pos < size ? data[pos++] : 0;
  }
  size_t next16() {
    size_t low = next();
    return low | size_t{next()} << 8;
  }
};

// The byte the model expects at an offset of a block with a seed.
static uint8_t pattern(uint8_t seed, size_t offset) {
  return static_cast<uint8_t>(seed * 167 + offset * 31 + (offset >> 9));
}

// Calls visit for the offsets of [0, usable) that are checked and that lie in
// [lo, hi); see FULL. The pages of a block above PROBED depend on its seed.
template <class F>
static void sample(size_t usable, uint8_t seed, size_t lo, size_t hi, F visit) {
  auto run = [&](size_t begin, size_t end) {
    end = std::min({end, hi, usable});
    for (begin = std::max(begin, lo); begin < end; ++begin) {
      visit(begin);
    }
  };
  if (usable <= FULL) {
    run(0, usable);
    return;
  }
  run(0, EDGE);
  run(usable - EDGE, usable);
  if (usable <= PROBED) {
    for (size_t page = 0; page < usable; page += PAGE) {
      run(page, page + PROBE);
    }
    return;
  }
  size_t stride = usable / PAGE / SPREAD;
  for (size_t i = 0; i < SPREAD; ++i) {
    size_t page = i * stride + (size_t{seed} * 131 + i * 17) % stride;
    run(page * PAGE, page * PAGE + PROBE);
  }
}

static bool is_power_of_two(size_t value) {
  return value != 0 && (value & (value - 1)) == 0;
}

// The sizes worth probing. This only biases the sampling toward places where
// the allocator changes behaviour; it is not an oracle, and a result is never
// judged by being on or off this list.
static std::vector<size_t> boundary_sizes(size_t heap_size, size_t whole) {
  std::vector<size_t> sizes{0, 1};
  for (size_t size = 16; size <= 128; size += 16) {
    sizes.push_back(size);
  }
  // Four classes per power of two up to MAX_FIXED (512 KiB).
  for (size_t c = 8; c < 56; ++c) {
    sizes.push_back((5 + c % 4) << (c / 4 + 3));
  }
  size_t limit = std::min(heap_size, PROBE_LIMIT);
  for (size_t size :
       {size_t{1024}, size_t{1025}, BLOCK, 2 * BLOCK, 3 * BLOCK, 16 * BLOCK,
        limit / 2, limit, heap_size + 1, SIZE_MAX / 2, SIZE_MAX}) {
    sizes.push_back(size);
  }
  if (whole != 0) {
    for (size_t size : {whole / 2, whole - BLOCK, whole, whole + BLOCK}) {
      sizes.push_back(size);
    }
  }
  return sizes;
}

// The largest request that a fresh heap of the given rounded size serves, found
// by bisection over whole blocks; zero if none. Nothing of the blocks is
// touched, and each is freed at once. A large run has fewer than 2^24 blocks.
static size_t calibrate(nalloc_heap *heap, size_t heap_size) {
  size_t good = 0;
  size_t bad = heap_size / BLOCK + 1;
  while (bad - good > 1) {
    size_t middle = good + (bad - good) / 2;
    void *p = nalloc_heap_alloc(heap, middle * BLOCK);
    if (p == nullptr) {
      bad = middle;
    } else {
      nalloc_heap_free(heap, p);
      good = middle;
    }
  }
  return good * BLOCK;
}

// One heap of an input and what is known of it.
struct Heap {
  nalloc_heap *heap = nullptr;
  // The size rounded up to a block. An unsized heap has none that is known:
  // size is what it reserves at most, and no request is judged by it.
  size_t size = 0;
  bool sized = false;
  // The largest request a fresh heap serves within the probe limit, in bytes.
  size_t whole = 0;
  std::vector<size_t> bounds;
  // The retention delay a thread starts with, in milliseconds.
  size_t delay = 20;
  // The usable bytes of its live blocks, which the registry keeps, and the
  // pressure profile's target for them.
  std::atomic<size_t> live{0};
  size_t target = 0;

  void open(nalloc_heap *h, size_t rounded, bool exact) {
    heap = h;
    size = rounded;
    sized = exact;
    whole = calibrate(h, std::min(rounded, PROBE_LIMIT));
    bounds = boundary_sizes(rounded, whole);
    if (size > BIG_HEAP) {
      delay = SIZE_MAX;
      nalloc_heap_retain(heap, delay);
    }
  }
};

struct Worker {
  std::thread thread;
  // Set, under the lock, when its script has ended.
  bool done = false;
};

// What the threads of one input share. The registry and the hand-off queue
// are guarded by mutexes, which order the tester's accesses to a block across
// threads on their own: a block freed by one thread and returned by the heap
// to another passes through the registry, and a handed-off block through the
// queue. Those happens-before edges come from the tester and would hide a
// missing one in nalloc for the accesses they order, so a lock is held only
// around the registry and the queue, never around a call into nalloc, and the
// heap's own synchronisation stays visible to TSan everywhere else.
struct Shared {
  Heap heaps[2];
  size_t count = 1;
  // Workers at most at once; zero in the single-threaded mode.
  size_t limit;
  Profile profile = Profile::Mixed;
  // The pressure and churn profiles keep `limit` workers alive, replacing each
  // that ends, until `budget` have been spawned. Their lifetimes lie in
  // [life_min, life_max], and their scripts and plans come from the spawner,
  // which wraps around the input.
  size_t budget = 0;
  size_t life_min = 1;
  size_t life_max = 1;
  Reader spawner{nullptr, 0};
  // Sizes at most, zero for the general ones, and, if `classes` is nonzero,
  // the only sizes drawn; hand-offs and takes per 256 operations; and per 256
  // workers, those that only free, those that detach often and those that
  // exit holding their blocks.
  size_t max_size = 0;
  size_t sizes[4] = {};
  size_t classes = 0;
  unsigned hand_off = 0;
  unsigned free_only = 0;
  unsigned detacher = 0;
  unsigned holding = 256;

  // Every live block of every thread, by address. A block leaves it before it
  // is freed or reallocated, since the heap may give its address to another
  // thread at once.
  std::mutex registry_lock;
  std::map<char *, Block> registry;

  // Guards the rest, and wakes main and the workers that wait on it.
  std::mutex lock;
  std::condition_variable changed;
  std::deque<Entry> queue;
  // Blocks that exited workers left for main.
  std::vector<Entry> leftovers;
  // Threads still to arrive at the start gate, and workers still running.
  size_t starting = 0;
  size_t running = 0;
  // A worker that sees park set stops, registered, and sets parked; it waits
  // until main clears parked, since park may be set again by then.
  std::atomic<bool> park{false};
  bool parked = false;
  unsigned parked_registered = 0;
  // A worker that sees hold set collects, gives its blocks to main (held) and
  // counts itself in holding; at stage 2 it collects again and counts itself
  // again, and it resumes when round changes.
  std::atomic<bool> hold{false};
  int stage = 0;
  size_t holding_count = 0;
  uint64_t round = 0;
  std::vector<Entry> held;
  // Ends the workers' scripts early.
  std::atomic<bool> stop{false};

  // Main's own.
  std::vector<std::unique_ptr<Worker>> workers;
  size_t spawned = 0;

  explicit Shared(size_t threads) : limit(threads) {}

  // Waits until every thread of a round has started; nothing after it.
  void arrive() {
    std::unique_lock guard(lock);
    if (starting == 0) {
      return;
    }
    --starting;
    changed.notify_all();
    changed.wait(guard, [&] { return starting == 0; });
  }
};

static void work(Shared *shared, Worker *self, int id, Reader script,
                 Plan plan);

// The live blocks of one thread, what the heap promised for them, and the
// operation under way, for the report.
struct Model {
  using Live = std::map<char *, Block>;

  Shared &shared;
  // The heap of the operation under way.
  size_t h = 0;
  nalloc_heap *heap;
  // 0 for main, then workers by the order they were spawned.
  int thread;
  Plan plan;
  // Per heap: the retention delay in force, in milliseconds; detached from a
  // detach until the next quiesce or barrier; and known to be registered: an
  // allocation succeeded since the last detach.
  size_t delay[2];
  bool detached[2] = {false, false};
  bool registered[2] = {false, false};
  // A worker's Exit.
  bool ended = false;
  // The last request of this thread failed: the pressure profile frees.
  bool starved = false;
  Live live;
  uint8_t seed;
  size_t index = 0;
  const char *op = "";
  size_t arg_size = 0;
  size_t arg_alignment = 0;
  const void *arg_pointer = nullptr;

  Model(Shared &s, int id, Plan p = {})
      : shared(s), heap(s.heaps[0].heap), thread(id), plan(p),
        delay{s.heaps[0].delay, s.heaps[1].delay},
        seed(static_cast<uint8_t>(id * 64)) {}

  Heap &cur() const { return shared.heaps[h]; }

  void use(size_t which) {
    h = which;
    heap = shared.heaps[which].heap;
  }

  // Whether a request is known to be larger than the heap.
  bool exceeds(size_t size) const { return cur().sized && size > cur().size; }

  // Main with no workers: what it frees, the heap gets back.
  bool alone() const { return thread == 0 && shared.workers.empty(); }

  [[noreturn]] void fail(const char *what) const {
    static std::mutex failing; // the first failure is reported
    int error = errno;
    failing.lock();
    if (g_run >= 0) {
      fprintf(stderr, "model: seed %llu run %ld\n",
              static_cast<unsigned long long>(g_seed), g_run);
    }
    if (g_file != nullptr) {
      fprintf(stderr, "model: file %s\n", g_file);
    }
    fprintf(stderr,
            "model: %s, thread %d of %zu: op #%zu %s heap %zu of %zu "
            "size=%zu alignment=%zu pointer=%p heap=%zu live=%zu: %s "
            "(errno=%d)\n",
            PROFILE_NAMES[static_cast<size_t>(shared.profile)], thread,
            shared.limit, index, op, h, shared.count, arg_size, arg_alignment,
            arg_pointer, cur().size, live.size(), what, error);
    die();
  }

  void expect(bool ok, const char *what) const {
    if (!ok) {
      fail(what);
    }
  }

  void begin(Op which, size_t size, size_t alignment, const void *pointer) {
    op = OP_NAMES[static_cast<size_t>(which)];
    arg_size = size;
    arg_alignment = alignment;
    arg_pointer = pointer;
    errno = 0;
  }

  // A size: a boundary and a small delta, or log-uniform. The delta wraps
  // around zero and SIZE_MAX on purpose. A profile with max_size draws
  // log-uniform sizes up to it only, or one of its few sizes.
  size_t size_arg(Reader &in) const {
    if (shared.classes != 0) {
      return shared.sizes[in.next() % shared.classes];
    }
    if (shared.max_size != 0) {
      return bounded_size(in, shared.max_size);
    }
    uint8_t mode = in.next();
    if (mode >= 0xC0) {
      unsigned exponent = in.next() % 27u;
      size_t mantissa = in.next();
      return (size_t{1} << exponent) + (exponent >= 8
                                            ? mantissa << (exponent - 8)
                                            : mantissa >> (8 - exponent));
    }
    const auto &bounds = cur().bounds;
    size_t base = bounds[in.next() % bounds.size()];
    return base + static_cast<size_t>(static_cast<int>(mode % 5) - 2);
  }

  static size_t bounded_size(Reader &in, size_t most) {
    unsigned exponent = in.next() % static_cast<unsigned>(std::bit_width(most));
    size_t size =
        (size_t{1} << exponent) + ((size_t{in.next()} << exponent) >> 8);
    return std::min(size, most);
  }

  // Powers of two, mostly in the range of the classes, and some that are not.
  static size_t alignment_arg(Reader &in) {
    unsigned v = in.next() & 31u;
    if (v < 22) {
      return size_t{1} << v;
    }
    switch (v) {
    case 22:
      return MAX_ALIGNMENT;
    case 23:
      return 0;
    case 24:
      return 3;
    case 25:
      return 48;
    default:
      return size_t{16} << (v - 26);
    }
  }

  Live::iterator pick(Reader &in) {
    size_t at = in.next();
    at = (at | size_t{in.next()} << 8) % live.size();
    return std::next(live.begin(), static_cast<std::ptrdiff_t>(at));
  }

  void fill(char *p, const Block &block) const {
    sample(block.usable, block.seed, 0, SIZE_MAX,
           [&](size_t i) { p[i] = static_cast<char>(pattern(block.seed, i)); });
  }

  // Checks the first length bytes of the block against its pattern.
  void verify(const char *p, const Block &block, size_t length) {
    arg_pointer = p;
    sample(block.usable, block.seed, 0, length, [&](size_t i) {
      expect(static_cast<uint8_t>(p[i]) == pattern(block.seed, i),
             "block contents changed");
    });
  }

  void verify_all() {
    for (const auto &[p, block] : live) {
      verify(p, block, block.usable);
    }
  }

  // Enters a block that the heap returned in the registry; it must not be or
  // overlap a live block of any thread.
  void enter(char *p, const Block &block) {
    std::lock_guard guard(shared.registry_lock);
    auto &registry = shared.registry;
    auto address = reinterpret_cast<uintptr_t>(p);
    auto next = registry.lower_bound(p);
    expect(next == registry.end() || next->first != p,
           "pointer is already live");
    expect(next == registry.end() ||
               address + block.usable <=
                   reinterpret_cast<uintptr_t>(next->first),
           "block overlaps the next live block");
    if (next != registry.begin()) {
      auto previous = std::prev(next);
      expect(reinterpret_cast<uintptr_t>(previous->first) +
                     previous->second.usable <=
                 address,
             "block overlaps the previous live block");
    }
    registry.emplace_hint(next, p, block);
    shared.heaps[block.heap].live.fetch_add(block.usable,
                                            std::memory_order_relaxed);
  }

  // Before a block goes back to the heap.
  void leave(char *p) {
    std::lock_guard guard(shared.registry_lock);
    auto it = shared.registry.find(p);
    expect(it != shared.registry.end(), "live block is not registered");
    shared.heaps[it->second.heap].live.fetch_sub(it->second.usable,
                                                 std::memory_order_relaxed);
    shared.registry.erase(it);
  }

  // The checks every new block passes, then it joins the model. `zeroed` bytes
  // of it must be zero.
  void admit(void *result, size_t size, size_t alignment, size_t zeroed) {
    char *p = static_cast<char *>(result);
    arg_pointer = p;
    auto address = reinterpret_cast<uintptr_t>(p);
    expect(address % 16 == 0, "result is not 16-byte aligned");
    expect(address % alignment == 0, "result is not aligned as requested");
    size_t usable = nalloc_heap_usable_size(heap, p);
    expect(usable >= 1 && usable >= size, "usable size is below the request");
    Block block{size, usable, ++seed, static_cast<uint8_t>(h)};
    enter(p, block);
    sample(usable, block.seed, 0, zeroed,
           [&](size_t i) { expect(p[i] == 0, "calloc block is not zero"); });
    fill(p, block);
    live.emplace(p, block);
  }

  // Blocks received from another thread join the model once verified.
  template <class C> void receive(C &blocks) {
    for (const auto &[p, block] : blocks) {
      verify(p, block, block.usable);
      live.emplace(p, block);
    }
  }

  // Main takes what the queue, the exited workers and, at a barrier, the held
  // workers hold.
  void take_all() {
    std::deque<Entry> queue;
    std::vector<Entry> leftovers;
    std::vector<Entry> held;
    {
      std::lock_guard guard(shared.lock);
      queue.swap(shared.queue);
      leftovers.swap(shared.leftovers);
      held.swap(shared.held);
    }
    receive(queue);
    receive(leftovers);
    receive(held);
  }

  // Verifies and frees every live block, each into its heap.
  void free_all() {
    for (auto &[p, block] : live) {
      verify(p, block, block.usable);
      leave(p);
      nalloc_heap_free(shared.heaps[block.heap].heap, p);
    }
    live.clear();
  }

  void collect_all() {
    for (size_t i = 0; i < shared.count; ++i) {
      nalloc_heap_collect(shared.heaps[i].heap);
    }
  }

  // Frees every live block and collects: what is left in the heaps is what a
  // client that freed everything has. Main, alone, frees the blocks of every
  // thread.
  void drain() {
    if (alone()) {
      take_all();
    }
    free_all();
    collect_all();
  }

  // After everything is freed, no block may stay busy: a request of the
  // calibrated size must succeed. design.md: a freed block returns to the pool
  // at once, and only its decommit waits for the retention delay.
  void expect_whole(size_t which) {
    size_t whole = shared.heaps[which].whole;
    if (whole == 0) {
      return;
    }
    size_t was = h;
    use(which);
    arg_size = whole;
    arg_alignment = 16;
    arg_pointer = nullptr;
    errno = 0;
    void *p = nalloc_heap_alloc(heap, whole);
    expect(p != nullptr, "the heap lost blocks: the largest request fails");
    arg_pointer = p;
    expect(nalloc_heap_usable_size(heap, p) >= whole,
           "usable size is below the request");
    nalloc_heap_free(heap, p);
    use(was);
  }

  // Joins the workers, at the end of their scripts or, with stop, before.
  // Their exit runs nalloc's own, through the heap's thread-specific key.
  void join(bool stop) {
    shared.stop = stop;
    for (auto &worker : shared.workers) {
      worker->thread.join();
    }
    shared.workers.clear();
    shared.stop = false;
  }

  // Joins the workers that have ended.
  void reap() {
    std::erase_if(shared.workers, [&](const std::unique_ptr<Worker> &worker) {
      bool done = false;
      {
        std::lock_guard guard(shared.lock);
        done = worker->done;
      }
      if (done) {
        worker->thread.join();
      }
      return done;
    });
  }

  // design.md (Thread exit and abandoned spans): exited workers released their
  // empty spans and abandoned the rest; remote frees to an abandoned span wait
  // until a thread adopts it or a purge check takes it, and
  // nalloc_heap_collect adopts abandoned spans of every class, but only for a
  // registered thread. After a detach, one small request registers main so
  // that the collect can, whether it succeeds or not.
  void rejoin() {
    for (size_t i = 0; i < shared.count; ++i) {
      if (detached[i]) {
        nalloc_heap *which = shared.heaps[i].heap;
        void *p = nalloc_heap_alloc(which, 16); // may fail: the heap is full
        detached[i] = false;
        nalloc_heap_free(which, p);
      }
    }
  }

  // Main, alone, frees every block of every thread.
  void quiesce(bool stop) {
    join(stop);
    rejoin();
    drain();
    for (size_t i = 0; i < shared.count; ++i) {
      expect_whole(i);
    }
  }

  // A request of at most `whole` bytes failed. If main is alone and the input
  // says so, the workload is dropped and the same request must succeed in the
  // emptied heap. Otherwise other threads may hold the memory. Returns NULL
  // when the failure is not judged.
  template <class F>
  void *retry(Reader &in, size_t size, size_t alignment, F call) {
    if (!alone() || size > cur().whole || alignment > BLOCK ||
        (in.next() & 1) == 0) {
      return nullptr;
    }
    drain();
    arg_pointer = nullptr;
    errno = 0;
    void *p = call();
    expect(p != nullptr, "request that fits the empty heap failed");
    return p;
  }

  // A result that is NULL needs ENOMEM; one that cannot fit the heap must be.
  template <class F>
  void accept(Reader &in, void *result, F call, size_t size, size_t alignment,
              bool cannot_fit, size_t zeroed = 0) {
    starved = result == nullptr;
    if (result == nullptr) {
      expect(errno == ENOMEM, "NULL without ENOMEM");
      result = retry(in, size, alignment, call);
      if (result == nullptr) {
        return;
      }
    }
    expect(!cannot_fit, "request larger than the heap succeeded");
    registered[h] = true;
    admit(result, size, alignment, zeroed);
  }

  void do_alloc(Reader &in, size_t size) {
    begin(Op::Alloc, size, 16, nullptr);
    auto call = [&] { return nalloc_heap_alloc(heap, size); };
    accept(in, call(), call, size, 16, exceeds(size));
  }

  void do_aligned(Reader &in, size_t alignment, size_t size) {
    begin(Op::Aligned, size, alignment, nullptr);
    auto call = [&] {
      return nalloc_heap_aligned_alloc(heap, alignment, size);
    };
    void *p = call();
    if (!is_power_of_two(alignment)) {
      expect(p == nullptr && errno == EINVAL,
             "invalid alignment must fail with EINVAL");
      return;
    }
    accept(in, p, call, size, alignment, exceeds(size) || exceeds(alignment));
  }

  void do_calloc(Reader &in, size_t count, size_t size) {
    size_t total = count * size; // wrapped on overflow
    bool overflow = size != 0 && total / size != count;
    if (!overflow && total > ZEROED && !alone()) {
      return do_alloc(in, total);
    }
    begin(Op::Calloc, overflow ? size : total, 16, nullptr);
    auto call = [&] {
      if (total > ZEROED) {
        nalloc_heap_retain(heap, 0);
        nalloc_heap_retain(heap, delay[h]);
      }
      errno = 0;
      return nalloc_heap_calloc(heap, count, size);
    };
    void *p = call();
    if (overflow) {
      expect(p == nullptr && errno == ENOMEM,
             "calloc overflow must fail with ENOMEM");
      return;
    }
    accept(in, p, call, total, 16, exceeds(total), total);
  }

  void do_realloc_null(Reader &in, size_t size) {
    begin(Op::ReallocNull, size, 16, nullptr);
    auto call = [&] { return nalloc_heap_realloc(heap, nullptr, size); };
    accept(in, call(), call, size, 16, exceeds(size));
  }

  void do_realloc(Reader &in, Live::iterator it, size_t size) {
    char *p = it->first;
    Block old = it->second;
    if (size > old.usable && old.usable > COPIED) {
      return do_free(it);
    }
    use(old.heap);
    begin(Op::Realloc, size, 16, p);
    leave(p);
    void *q = nalloc_heap_realloc(heap, p, size);
    if (size == 0) {
      expect(q == nullptr, "realloc to zero must return NULL");
      live.erase(it);
      return;
    }
    starved = q == nullptr;
    if (q == nullptr) {
      expect(errno == ENOMEM, "NULL without ENOMEM");
      expect(size > old.usable, "realloc failed though it fits the capacity");
      enter(p, old);
      verify(p, old, old.usable);
      // The original is freed with the rest, and the request is made afresh.
      auto call = [&] { return nalloc_heap_realloc(heap, nullptr, size); };
      if (void *r = retry(in, size, 16, call)) {
        expect(!exceeds(size), "request larger than the heap succeeded");
        admit(r, size, 16, 0);
      }
      return;
    }
    expect(!exceeds(size), "request larger than the heap succeeded");
    // The header keeps the pointer on any shrink; design.md (Shrinking) lets a
    // shrink below a quarter of the capacity and at least 1 KiB smaller move,
    // so only that is allowed.
    expect(size > old.usable ||
               (size < old.usable / 4 && old.usable - size >= 1024) || q == p,
           "realloc moved though it fits the capacity");
    verify(static_cast<char *>(q), old, std::min(old.requested, size));
    live.erase(it);
    admit(q, size, 16, 0);
  }

  void do_free(Live::iterator it) {
    char *p = it->first;
    use(it->second.heap);
    begin(Op::Free, it->second.requested, 16, p);
    verify(p, it->second, it->second.usable);
    leave(p);
    nalloc_heap_free(heap, p);
    live.erase(it);
  }

  void do_free_null() {
    begin(Op::FreeNull, 0, 0, nullptr);
    nalloc_heap_free(heap, nullptr);
  }

  void do_usable(Live::iterator it) {
    use(it->second.heap);
    begin(Op::Usable, it->second.requested, 16, it->first);
    expect(nalloc_heap_usable_size(heap, it->first) == it->second.usable,
           "usable size of a live block changed");
  }

  void do_usable_null() {
    begin(Op::UsableNull, 0, 0, nullptr);
    expect(nalloc_heap_usable_size(heap, nullptr) == 0,
           "usable size of NULL is not zero");
  }

  void do_collect() {
    begin(Op::Collect, 0, 0, nullptr);
    nalloc_heap_collect(heap);
    verify_all();
  }

  void do_retain(Reader &in) {
    static constexpr size_t DELAYS[] = {0, 20, SIZE_MAX};
    delay[h] = DELAYS[in.next() % 3];
    if (cur().size > BIG_HEAP) {
      delay[h] = SIZE_MAX;
    }
    begin(Op::Retain, delay[h], 0, nullptr);
    nalloc_heap_retain(heap, delay[h]);
    verify_all();
  }

  void do_detach() {
    begin(Op::Detach, 0, 0, nullptr);
    expect(nalloc_heap_detach(heap), "detach failed");
    detached[h] = true;
    registered[h] = false;
    verify_all();
  }

  // Main, alone: the old pointers of every thread in this heap are gone; with
  // no collect, the heap must be as empty as after a quiesce.
  void do_reset() {
    begin(Op::Reset, 0, 0, nullptr);
    expect(nalloc_heap_reset(heap), "reset failed");
    auto gone = [&](const auto &entry) { return entry.second.heap == h; };
    std::erase_if(live, gone);
    std::erase_if(shared.registry, gone);
    std::erase_if(shared.queue, gone);
    std::erase_if(shared.leftovers, gone);
    cur().live = 0;
    expect_whole(h);
  }

  void do_quiesce(Reader &in) {
    begin(Op::Quiesce, 0, 0, nullptr);
    quiesce((in.next() & 1) != 0);
  }

  // A leak check with the workers alive. They collect, posting what they
  // gathered, give main their blocks and wait; main frees every block, most
  // of them remote frees into the spans of live owners, and collects; the
  // workers collect again, taking in those frees and releasing the spans they
  // emptied; then each heap must serve its largest request. Workers that
  // ended meanwhile are joined first, so that their exits are over.
  void do_barrier() {
    begin(Op::Barrier, 0, 0, nullptr);
    std::unique_lock guard(shared.lock);
    shared.stage = 1;
    shared.holding_count = 0;
    shared.hold = true;
    shared.changed.wait(guard,
                        [&] { return shared.holding_count == shared.running; });
    size_t held = shared.holding_count;
    guard.unlock();
    reap();
    take_all();
    free_all();
    rejoin();
    collect_all();
    guard.lock();
    shared.stage = 2;
    shared.holding_count = 0;
    shared.changed.notify_all();
    shared.changed.wait(guard, [&] { return shared.holding_count == held; });
    guard.unlock();
    collect_all();
    for (size_t i = 0; i < shared.count; ++i) {
      expect_whole(i);
    }
    guard.lock();
    shared.stage = 0;
    shared.hold = false;
    ++shared.round;
    shared.changed.notify_all();
  }

  // A worker's side of do_barrier.
  void hold() {
    std::unique_lock guard(shared.lock);
    if (shared.stage != 1) {
      return;
    }
    uint64_t round = shared.round;
    guard.unlock();
    verify_all();
    collect_all();
    guard.lock();
    shared.held.insert(shared.held.end(), live.begin(), live.end());
    live.clear();
    ++shared.holding_count;
    shared.changed.notify_all();
    shared.changed.wait(guard, [&] { return shared.stage == 2; });
    guard.unlock();
    collect_all();
    guard.lock();
    ++shared.holding_count;
    shared.changed.notify_all();
    shared.changed.wait(guard, [&] { return shared.round != round; });
  }

  void do_hand_off(Live::iterator it) {
    begin(Op::HandOff, it->second.requested, 16, it->first);
    verify(it->first, it->second, it->second.usable);
    {
      std::lock_guard guard(shared.lock);
      shared.queue.emplace_back(*it);
    }
    live.erase(it);
  }

  // Its later free or realloc is a remote one, unless it came back to its
  // owner.
  void do_take() {
    begin(Op::Take, 0, 0, nullptr);
    std::vector<Entry> taken;
    {
      std::lock_guard guard(shared.lock);
      if (!shared.queue.empty()) {
        taken.push_back(shared.queue.front());
        shared.queue.pop_front();
      }
    }
    receive(taken);
  }

  // Widens the windows of races.
  void do_yield(Reader &in) {
    size_t length = in.next();
    begin(Op::Yield, length, 0, nullptr);
    if (length < 64) {
      std::this_thread::yield();
      return;
    }
    for (size_t i = 0; i < length * 64; ++i) {
      std::atomic_signal_fence(std::memory_order_seq_cst);
    }
  }

  void spawn(Reader script, Plan how) {
    auto worker = std::make_unique<Worker>();
    {
      std::lock_guard guard(shared.lock);
      ++shared.running;
    }
    worker->thread =
        std::thread(work, &shared, worker.get(),
                    static_cast<int>(++shared.spawned), script, how);
    shared.workers.push_back(std::move(worker));
  }

  // Starts a mixed worker on the next script of the input. A worker that ends
  // first is joined, so that the new one may take its thread slot.
  void spawn_next(Reader &in) {
    size_t length = size_t{in.next()} * SEGMENT; // before pos is read
    length = std::min(length, in.size - in.pos);
    Reader script{in.data + in.pos, length};
    in.pos += length;
    spawn(script, Plan{});
  }

  // Starts a worker of the pressure or churn profile on a script that starts
  // anywhere in the input and wraps; its plan comes from the spawner.
  void spawn_planned() {
    Reader &s = shared.spawner;
    size_t offset = s.next16() % s.size;
    Plan how;
    size_t span = shared.life_max - shared.life_min + 1;
    how.lifetime = shared.life_min + s.next16() % span;
    unsigned kind = s.next();
    how.kind = kind < shared.free_only                     ? Kind::FreeOnly
               : kind < shared.free_only + shared.detacher ? Kind::Detacher
                                                           : Kind::Normal;
    how.holds = s.next() < shared.holding;
    spawn(Reader{s.data, s.size, offset, true}, how);
  }

  // Keeps `limit` planned workers alive while the budget lasts.
  void replenish() {
    if (shared.budget == 0) {
      return;
    }
    reap();
    while (shared.workers.size() < shared.limit &&
           shared.spawned < shared.budget) {
      spawn_planned();
    }
  }

  // After main's script: spends the rest of the budget as workers end.
  void spend() {
    for (replenish(); shared.spawned < shared.budget; replenish()) {
      std::unique_lock guard(shared.lock);
      shared.changed.wait(
          guard, [&] { return shared.running < shared.workers.size(); });
    }
  }

  void do_spawn(Reader &in) {
    begin(Op::Spawn, 0, 0, nullptr);
    reap();
    if (shared.workers.size() < shared.limit) {
      spawn_next(in);
    }
  }

  // Starts the first round: every worker and main pass the gate together.
  void start(Reader &in) {
    {
      std::lock_guard guard(shared.lock);
      shared.starting = shared.limit + 1;
    }
    for (size_t i = 0; i < shared.limit; ++i) {
      if (shared.budget != 0) {
        spawn_planned();
      } else {
        spawn_next(in);
      }
    }
    shared.arrive();
  }

  // With a worker parked and registered, reset and destroy of its heap must
  // refuse (nalloc.h: EBUSY while another thread is registered), and change
  // nothing.
  void do_park() {
    begin(Op::Park, 0, 0, nullptr);
    std::unique_lock guard(shared.lock);
    shared.park = true;
    shared.changed.wait(guard,
                        [&] { return shared.parked || shared.running == 0; });
    unsigned held = shared.parked ? shared.parked_registered : 0;
    guard.unlock();
    for (size_t i = 0; i < shared.count; ++i) {
      if ((held >> i & 1) == 0) {
        continue;
      }
      use(i);
      errno = 0;
      bool reset = nalloc_heap_reset(heap);
      expect(!reset && errno == EBUSY,
             "reset with another thread registered must fail with EBUSY");
      errno = 0;
      bool destroyed = nalloc_heap_destroy(heap);
      expect(!destroyed && errno == EBUSY,
             "destroy with another thread registered must fail with EBUSY");
      verify_all();
    }
    guard.lock();
    shared.park = false;
    shared.parked = false;
    shared.changed.notify_all();
  }

  // A worker's side of do_park: it registers with the heap of its current
  // operation if it is not known to be, unless it only frees, and waits.
  void park() {
    if (!registered[h] && plan.kind != Kind::FreeOnly) {
      begin(Op::Park, 16, 16, nullptr);
      if (void *p = nalloc_heap_alloc(heap, 16)) {
        registered[h] = true;
        admit(p, 16, 16, 0);
      }
    }
    {
      std::unique_lock guard(shared.lock);
      if (!shared.park || shared.parked) {
        return;
      }
      shared.parked = true;
      shared.parked_registered = 0;
      for (size_t i = 0; i < shared.count; ++i) {
        shared.parked_registered |= (registered[i] ? 1u : 0u) << i;
      }
      shared.changed.notify_all();
      shared.changed.wait(guard, [&] { return !shared.parked; });
    }
    verify_all();
  }

  // The end of a worker: its blocks go to the queue, for any thread to free,
  // or to main, which frees them at the next quiesce. Either way they are
  // freed by another thread, into spans whose owner may have exited. A worker
  // whose plan says so frees them itself first.
  void hand_over(Reader &in) {
    ++index;
    begin(Op::Exit, 0, 0, nullptr);
    if (!plan.holds) {
      free_all();
    }
    verify_all();
    bool queue = (in.next() & 1) == 0;
    std::lock_guard guard(shared.lock);
    if (queue) {
      shared.queue.insert(shared.queue.end(), live.begin(), live.end());
    } else {
      shared.leftovers.insert(shared.leftovers.end(), live.begin(), live.end());
    }
    live.clear();
  }

  // What an operation becomes in this thread: reset and quiesce need main
  // alone, and only main spawns, parks and holds a barrier.
  Op adapt(Op which) const {
    bool main = thread == 0;
    switch (which) {
    case Op::Reset:
      return !main ? Op::Collect : alone() ? Op::Reset : Op::Park;
    case Op::Quiesce:
    case Op::Barrier:
      return main ? which : Op::Collect;
    case Op::Spawn:
      return main ? Op::Spawn : Op::Yield;
    case Op::Park:
      return main && !alone() ? Op::Park : Op::Yield;
    case Op::Exit:
      return main ? Op::Yield : Op::Exit;
    default:
      return which;
    }
  }

  // Pressure: rare operations at 2 in 256, then hand-offs and takes at the
  // profile's rate, then filling below the target and hovering above it or
  // after a request of this thread failed.
  Op decode_pressure(uint8_t byte, Reader &in) const {
    if (byte < 2) {
      return RARE_OPS[in.next() & 15];
    }
    if (byte - 2u < shared.hand_off) {
      return byte & 1 ? Op::HandOff : Op::Take;
    }
    bool below =
        !starved && cur().live.load(std::memory_order_relaxed) < cur().target;
    return (below ? FILL_OPS : HOVER_OPS)[byte & 15];
  }

  // Churn: a thread that only frees never allocates, and a detacher detaches
  // at one operation in eight; the rest as in pressure, rare at 8 in 256.
  Op decode_churn(uint8_t byte, Reader &in) const {
    if (plan.kind == Kind::FreeOnly) {
      return FREE_OPS[byte & 15];
    }
    if (plan.kind == Kind::Detacher && (byte & 7) == 0) {
      return Op::Detach;
    }
    if (byte < 8) {
      return RARE_OPS[in.next() & 15];
    }
    if (byte - 8u < shared.hand_off) {
      return byte & 1 ? Op::HandOff : Op::Take;
    }
    return CHURN_OPS[byte & 15];
  }

  Op decode(Reader &in) const {
    uint8_t byte = in.next();
    switch (shared.profile) {
    case Profile::Pressure:
      return decode_pressure(byte, in);
    case Profile::Churn:
      return decode_churn(byte, in);
    default:
      return decode_op(byte, shared.limit != 0);
    }
  }

  void step(Reader &in) {
    if (shared.count > 1) {
      use(in.next() & 1);
    }
    Op which = adapt(decode(in));
    bool grows = which == Op::Alloc || which == Op::Aligned ||
                 which == Op::Calloc || which == Op::ReallocNull;
    if (live.size() >= MAX_LIVE && grows) {
      which = Op::Free;
    }
    if (live.empty()) {
      which = which == Op::Free      ? Op::FreeNull
              : which == Op::Realloc ? Op::ReallocNull
              : which == Op::Usable  ? Op::UsableNull
              : which == Op::HandOff ? Op::Take
                                     : which;
    }
    ++index;
    dispatch(which, in);
  }

  void dispatch(Op which, Reader &in) {
    switch (which) {
    case Op::Alloc:
      return do_alloc(in, size_arg(in));
    case Op::Aligned: {
      size_t alignment = alignment_arg(in);
      return do_aligned(in, alignment, size_arg(in));
    }
    case Op::Calloc: {
      uint8_t selector = in.next();
      size_t count = selector & 0x80 ? size_arg(in) : selector;
      return do_calloc(in, count, size_arg(in));
    }
    case Op::Realloc: {
      auto it = pick(in);
      return do_realloc(in, it, size_arg(in));
    }
    case Op::ReallocNull:
      return do_realloc_null(in, size_arg(in));
    case Op::Free:
      return do_free(pick(in));
    case Op::FreeNull:
      return do_free_null();
    case Op::Usable:
      return do_usable(pick(in));
    case Op::UsableNull:
      return do_usable_null();
    default:
      return dispatch_rare(which, in);
    }
  }

  void dispatch_rare(Op which, Reader &in) {
    switch (which) {
    case Op::Collect:
      return do_collect();
    case Op::Retain:
      return do_retain(in);
    case Op::Detach:
      return do_detach();
    case Op::Reset:
      return do_reset();
    case Op::Quiesce:
      return do_quiesce(in);
    case Op::Barrier:
      return do_barrier();
    case Op::HandOff:
      return do_hand_off(pick(in));
    case Op::Take:
      return do_take();
    case Op::Yield:
      return do_yield(in);
    case Op::Spawn:
      return do_spawn(in);
    case Op::Park:
      return do_park();
    case Op::Exit:
      ended = true;
      return;
    default:
      return;
    }
  }

  // Frees what is left, as a client would before destroying the heaps.
  void finish() {
    ++index;
    op = "finish";
    arg_size = arg_alignment = 0;
    arg_pointer = nullptr;
    quiesce(false);
    for (size_t i = 0; i < shared.count; ++i) {
      use(i);
      expect(nalloc_heap_detach(heap), "final detach failed");
      expect(nalloc_heap_destroy(heap), "destroy failed");
    }
  }
};

// A worker runs its script, holding or parking when main asks, until it ends,
// Exit, its lifetime, or main stops it.
static void work(Shared *shared, Worker *self, int id, Reader script,
                 Plan plan) {
  Model model(*shared, id, plan);
  shared->arrive();
  while (!script.empty() && model.index < plan.lifetime && !model.ended &&
         !shared->stop.load(std::memory_order_relaxed)) {
    if (shared->hold.load(std::memory_order_relaxed)) {
      model.hold();
    }
    if (shared->park.load(std::memory_order_relaxed)) {
      model.park();
    }
    model.step(script);
  }
  model.hand_over(script);
  std::lock_guard guard(shared->lock);
  --shared->running;
  self->done = true;
  shared->changed.notify_all();
}

// The sizes nalloc_heap_create must refuse, with EINVAL.
static void check_create_refusals() {
  static constexpr size_t REFUSED[] = {1,
                                       BLOCK,
                                       size_t{1} << 20 >> 1,
                                       (size_t{1} << 20) - 1,
                                       (size_t{1} << 47) + 1,
                                       size_t{1} << 48,
                                       SIZE_MAX};
  for (size_t size : REFUSED) {
    errno = 0;
    nalloc_heap *heap = nalloc_heap_create(size);
    if (heap != nullptr || errno != EINVAL) {
      fprintf(stderr, "model: create(%zu) must fail with EINVAL (errno=%d)\n",
              size, errno);
      die();
    }
  }
}

// The size a heap byte selects. Most weight on the small heaps, which reach
// exhaustion; 0 is unsized, and 2 TiB, the slowest, comes from one byte value
// in 256. The pressure profile takes 1 to 4 MiB by blocks.
static size_t heap_request(uint8_t choice, Profile profile) {
  static constexpr size_t HEAP_SIZES[32] = {
      MIB,         MIB,      MIB,       MIB,       MIB,     MIB,      MIB + 1,
      MIB + BLOCK, 2 * MIB,  2 * MIB,   2 * MIB,   2 * MIB, 3 * MIB,  3 * MIB,
      4 * MIB,     4 * MIB,  4 * MIB,   8 * MIB,   8 * MIB, 16 * MIB, 16 * MIB,
      64 * MIB,    64 * MIB, 256 * MIB, 256 * MIB, GIB,     GIB,      16 * GIB,
      16 * GIB,    0,        0,         16 * MIB};
  if (profile == Profile::Pressure) {
    return MIB + choice % 49 * BLOCK;
  }
  return choice == 255 ? 2048 * GIB : HEAP_SIZES[choice % 32];
}

// Creates a heap; false only if 2 TiB cannot be reserved.
static bool open_heap(Heap &heap, size_t requested) {
  errno = 0;
  nalloc_heap *created = nalloc_heap_create(requested);
  if (created == nullptr) {
    if (errno == ENOMEM && requested >= 2048 * GIB) {
      return false;
    }
    fprintf(stderr, "model: heap of %zu bytes was not created (errno=%d)\n",
            requested, errno);
    die();
  }
  bool sized = requested != 0;
  heap.open(created, sized ? (requested + BLOCK - 1) / BLOCK * BLOCK : 16 * GIB,
            sized);
  return true;
}

// The parameters of the pressure and churn profiles, from the bytes after the
// header. The spawner reads the input from here on, wrapping.
static void configure(Shared &shared, Reader &in) {
  if (shared.profile == Profile::Pressure) {
    shared.limit = 2 + in.next() % (PRESSURE_WORKERS - 1);
    shared.budget = shared.limit * (1 + in.next() % 3);
    shared.life_max = 32 + size_t{in.next()} * PRESSURE_STEP;
    shared.life_min = shared.life_max / 2;
    size_t percent = 70 + in.next() % 29;
    for (size_t i = 0; i < shared.count; ++i) {
      shared.heaps[i].target = shared.heaps[i].whole / 100 * percent;
    }
    shared.max_size = in.next() & 1 ? 1024 : 128 * 1024;
    shared.classes = in.next() % 5;
    for (size_t i = 0; i < shared.classes; ++i) {
      shared.sizes[i] = Model::bounded_size(in, shared.max_size);
    }
    shared.hand_off = in.next() / 2u;
  } else if (shared.profile == Profile::Churn) {
    shared.limit = 2 + in.next() % (MAX_WORKERS - 1);
    shared.budget = BUDGET_BASE + in.next() % BUDGET_RANGE * BUDGET_STEP;
    shared.life_max = 1 + in.next() % CHURN_LIFE;
    shared.holding = in.next();
    shared.free_only = in.next() / 2u;
    shared.detacher = in.next() / 4u;
    shared.max_size = in.next() & 1 ? 1024 : 64 * 1024;
    shared.hand_off = 64 + in.next() / 2u;
  }
  if (shared.profile != Profile::Mixed) {
    shared.budget = std::max(shared.budget, shared.limit);
  }
  shared.spawner = Reader{in.data, in.size, in.pos, true};
}

// The header: the size of the first heap; the mode, whose odd values are
// threaded and pick the mixed workers; a second heap, for one value in four,
// and its size; and the profile of the threaded mode.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size == 0) {
    return 0;
  }
  g_input = data;
  g_input_size = size;
  check_create_refusals();
  Reader in{data, size};
  uint8_t choice = in.next();
#ifdef NALLOC_FUZZER
  // The scans over millions of blocks take minutes with coverage counters.
  if (choice == 255) {
    return 0;
  }
#endif
  uint8_t mode = in.next();
  uint8_t second = in.next();
  uint8_t kind = in.next();
  bool threaded = (mode & 1) != 0;
  Profile profile = threaded ? static_cast<Profile>(kind % 3) : Profile::Mixed;
  Shared shared(threaded ? 2 + (mode >> 1) % (MIXED_WORKERS - 1) : 0);
  shared.profile = profile;
  if (!open_heap(shared.heaps[0], heap_request(choice, profile))) {
    return 0;
  }
  if (second % 4 == 0) {
    shared.count = 2;
    open_heap(shared.heaps[1],
              heap_request(static_cast<uint8_t>(second >> 2), profile));
  }
  configure(shared, in);
  Model model(shared, 0);
  if (threaded) {
    model.start(in);
  }
  while (!in.empty()) {
    model.replenish();
    model.step(in);
  }
  model.spend();
  model.finish();
  return 0;
}

#ifndef NALLOC_FUZZER
static std::vector<uint8_t> read_file(const char *path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    fprintf(stderr, "model: cannot read %s\n", path);
    std::exit(2);
  }
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

// A random input: threaded with a profile in [0, 3), threaded with a random
// profile with THREADED, and of a random mode with RANDOM.
static constexpr int THREADED = -1;
static constexpr int RANDOM = -2;
static std::vector<uint8_t> generate(std::mt19937_64 &random, int profile) {
  std::vector<uint8_t> input(2048 + random() % 4096);
  for (uint8_t &byte : input) {
    byte = static_cast<uint8_t>(random());
  }
  if (profile != RANDOM) {
    input[1] |= 1;
  }
  if (profile >= 0) {
    input[3] = static_cast<uint8_t>(input[3] / 3 * 3 + profile);
  }
  return input;
}

// Writes SEEDS inputs per profile and of the single-threaded mode into a
// directory, every other one with two heaps, to start libFuzzer inside each.
static int write_seeds(const char *directory) {
  static constexpr int SEEDS = 4;
  std::mt19937_64 random(1);
  for (int profile = -1; profile < 3; ++profile) {
    for (int i = 0; i < SEEDS; ++i) {
      std::vector<uint8_t> input = generate(random, profile);
      input[1] = static_cast<uint8_t>(profile < 0 ? input[1] & 0xFE : input[1]);
      input[0] = static_cast<uint8_t>(input[0] % 32);
      input[2] = static_cast<uint8_t>(i % 2 == 0 ? input[2] | 1 : 4 * i);
      std::string path = std::string(directory) + "/" +
                         (profile < 0 ? "single" : PROFILE_NAMES[profile]) +
                         "-" + std::to_string(i);
      if (!save(path.c_str(), input.data(), input.size())) {
        fprintf(stderr, "model: cannot write %s\n", path.c_str());
        return 2;
      }
    }
  }
  printf("model: seeds written to %s\n", directory);
  return 0;
}

// Runs random inputs from a seed: `runs` of them, or with `seconds`, as many
// as run in that time, from a random seed if it is 0.
static void run_generated(uint64_t seed, long runs, long seconds, int profile) {
  if (seed == 0 && seconds != 0) {
    seed = std::random_device()();
    printf("model: seed %llu\n", static_cast<unsigned long long>(seed));
    fflush(stdout);
  }
  std::mt19937_64 random(seed);
  g_seed = seed;
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  for (g_run = 0;
       seconds != 0 ? std::chrono::steady_clock::now() < end : g_run < runs;
       ++g_run) {
    std::vector<uint8_t> input = generate(random, profile);
    LLVMFuzzerTestOneInput(input.data(), input.size());
  }
  printf("model: %ld runs from seed %llu passed\n", g_run,
         static_cast<unsigned long long>(seed));
}

// The profile of a name; exits if there is none.
static int profile_named(std::string_view name) {
  auto found =
      std::find(std::begin(PROFILE_NAMES), std::end(PROFILE_NAMES), name);
  if (found == std::end(PROFILE_NAMES)) {
    fprintf(stderr, "model: unknown profile %.*s\n",
            static_cast<int>(name.size()), name.data());
    std::exit(2);
  }
  return static_cast<int>(found - std::begin(PROFILE_NAMES));
}

// Without files, --runs random inputs from --seed, all in the threaded mode
// with --threads, and of one profile with --profile; see run_generated for
// --seconds. With files, each input --repeat times. --write-seeds DIR writes a
// seed corpus and exits.
int main(int argc, char **argv) {
  uint64_t seed = 1;
  long runs = 30;
  long seconds = 0;
  long repeat = 1;
  int profile = RANDOM;
  std::vector<const char *> files;
  for (int i = 1; i < argc; ++i) {
    std::string_view argument = argv[i];
    if (argument == "--seed" && i + 1 < argc) {
      seed = std::strtoull(argv[++i], nullptr, 0);
    } else if (argument == "--runs" && i + 1 < argc) {
      runs = std::strtol(argv[++i], nullptr, 0);
    } else if (argument == "--seconds" && i + 1 < argc) {
      seconds = std::strtol(argv[++i], nullptr, 0);
    } else if (argument == "--repeat" && i + 1 < argc) {
      repeat = std::strtol(argv[++i], nullptr, 0);
    } else if (argument == "--threads") {
      profile = profile == RANDOM ? THREADED : profile;
    } else if (argument == "--profile" && i + 1 < argc) {
      profile = profile_named(argv[++i]);
    } else if (argument == "--write-seeds" && i + 1 < argc) {
      return write_seeds(argv[++i]);
    } else {
      files.push_back(argv[i]);
    }
  }
  for (const char *path : files) {
    std::vector<uint8_t> input = read_file(path);
    g_file = path;
    for (long i = 0; i < repeat; ++i) {
      LLVMFuzzerTestOneInput(input.data(), input.size());
    }
    printf("model: %s passed %ld times\n", path, repeat);
  }
  if (files.empty()) {
    run_generated(seed, runs, seconds, profile);
  }
  return 0;
}
#endif
