//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "support.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// The geometry the tests rely on; see docs/design.md.
static constexpr size_t BLOCK = 65536;
static constexpr size_t MAX_FIXED = 512 * 1024;
static const size_t PAGE = page_size();

static uint32_t next(uint32_t *seed) {
  *seed = *seed * 1664525U + 1013904223U;
  return *seed >> 8;
}

// Sleep for at least the requested time, even when a signal interrupts it.
static void sleep_ms(long milliseconds) {
  std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

// Every test runs in its own heap, so nothing carries over between them.
struct Heap {
  Heap() {
    heap = nalloc_heap_create(0);
    NTEST_REQUIRE_NE(heap, nullptr);
  }
  ~Heap() {
    if (heap != nullptr) {
      NTEST_REQUIRE(nalloc_heap_detach(heap));
      NTEST_REQUIRE(nalloc_heap_destroy(heap));
    }
  }
  void *alloc(size_t size) { return nalloc_heap_alloc(heap, size); }
  void release(void *pointer) { nalloc_heap_free(heap, pointer); }
  size_t usable(const void *pointer) {
    return nalloc_heap_usable_size(heap, pointer);
  }
  nalloc_heap *heap = nullptr;
};

NTEST_F(Heap, "Heap.EverySizeIsAlignedUsableAndDisjoint") {
  std::vector<size_t> sizes;
  for (size_t size = 0; size <= 700; ++size) {
    sizes.push_back(size);
  }
  for (size_t power = 1024; power <= 4 * MAX_FIXED; power *= 2) {
    for (size_t delta : {size_t(-1), size_t(0), size_t(1)}) {
      sizes.push_back(power + delta);
    }
    sizes.push_back(power + power / 4 + 1);
  }
  std::vector<std::pair<uintptr_t, size_t>> live;
  for (size_t size : sizes) {
    void *pointer = alloc(size);
    NTEST_REQUIRE_NE_MSG(pointer, nullptr, "size=", size);
    NTEST_REQUIRE_EQ_MSG(reinterpret_cast<uintptr_t>(pointer) % 16, 0U,
                         "size=", size);
    size_t capacity = usable(pointer);
    const size_t minimum = std::max<size_t>(size, 16);
    NTEST_REQUIRE_GE_MSG(capacity, minimum, "size=", size);
    if (size >= 129 && size <= MAX_FIXED) {
      NTEST_REQUIRE_LE_MSG(
          capacity, size + size / 4 + 64,
          "size=", size); // classes are 25% apart; big strides add a cache line
    }
    if (size > MAX_FIXED) {
      NTEST_REQUIRE_EQ_MSG(capacity % BLOCK, 0U, "size=", size);
    }
    memset(pointer, 0x5a, std::min<size_t>(capacity, 4096));
    live.emplace_back(reinterpret_cast<uintptr_t>(pointer), capacity);
  }
  std::sort(live.begin(), live.end());
  for (size_t i = 1; i < live.size(); ++i) {
    NTEST_REQUIRE_GE(live[i].first, live[i - 1].first + live[i - 1].second);
  }
  for (auto [address, capacity] : live) {
    release(reinterpret_cast<void *>(address));
  }
}

NTEST_F(Heap, "Heap.SmallClassesAreSixteenBytesApartThroughOneTwentyEight") {
  for (size_t size = 1; size <= 128; ++size) {
    void *pointer = alloc(size);
    NTEST_CHECK_EQ(usable(pointer), (size + 15) / 16 * 16);
    release(pointer);
  }
}

// Big slots are a cache line longer than their size: equal objects allocated
// one after another start on different cache sets, so walking the same offset
// in each does not evict itself. Aligned requests still get aligned slots.
NTEST_F(Heap, "Heap.EqualBigObjectsStartOnDifferentCacheSets") {
  for (size_t size : {size_t(1024), size_t(4096), size_t(65536)}) {
    std::set<uintptr_t> sets;
    std::vector<void *> objects;
    for (int i = 0; i < 16; ++i) {
      objects.push_back(alloc(size));
      sets.insert(reinterpret_cast<uintptr_t>(objects.back()) / 64 % 64);
    }
    NTEST_CHECK_EQ_MSG(sets.size(), 16U, "size=", size);
    void *aligned = nalloc_heap_aligned_alloc(heap, size, size);
    NTEST_CHECK_EQ_MSG(reinterpret_cast<uintptr_t>(aligned) % size, 0U,
                       "size=", size);
    objects.push_back(aligned);
    for (void *p : objects) {
      release(p);
    }
  }
}

NTEST_F(Heap, "Heap.FreedSlotsComeBackNewestFirst") {
  for (size_t size : {size_t(16), size_t(200), size_t(3000), size_t(20000)}) {
    void *a = alloc(size), *b = alloc(size), *c = alloc(size);
    release(a);
    release(b);
    release(c);
    NTEST_CHECK_EQ(alloc(size), c);
    NTEST_CHECK_EQ(alloc(size), b);
    NTEST_CHECK_EQ(alloc(size), a);
  }
}

// The allocator keeps no metadata in freed memory: freeing more slots than a
// thread recycles, from its own thread and from another, and taking them back
// through their spans leaves every freed byte as the program wrote it.
NTEST_F(Heap, "Heap.FreedMemoryIsNeverWritten") {
  for (size_t size : {size_t(16), size_t(200), size_t(3000)}) {
    std::vector<unsigned char *> own, other;
    for (int i = 0; i < 300; ++i) {
      own.push_back(static_cast<unsigned char *>(alloc(size)));
      other.push_back(static_cast<unsigned char *>(alloc(size)));
      memset(own.back(), 0xA5, size);
      memset(other.back(), 0x5A, size);
    }
    for (unsigned char *p : own) {
      release(p);
    }
    std::thread([&] {
      for (unsigned char *p : other) {
        nalloc_heap_free(heap, p);
      }
      nalloc_heap_detach(heap);
    }).join();
    nalloc_heap_collect(heap); // takes the other thread's returns back
    for (size_t i = 0; i < own.size(); ++i) {
      NTEST_REQUIRE_EQ_MSG(std::count(own[i], own[i] + size, 0xA5), long(size),
                           "size=", size);
      NTEST_REQUIRE_EQ_MSG(std::count(other[i], other[i] + size, 0x5A),
                           long(size), "size=", size);
    }
    std::set<void *> again;
    for (size_t i = 0; i < 2 * own.size(); ++i) {
      again.insert(alloc(size)); // the freed slots come back, each once
    }
    NTEST_CHECK_EQ(again.size(), 2 * own.size());
    for (void *p : again) {
      release(p);
    }
  }
}

// A thread recycles up to 64 slots per class through 4 KiB strides: a batch of
// 64 freed objects comes back whole, newest first.
NTEST_F(Heap, "Heap.BatchesOf64ComeBackWholeThroughFourKiB") {
  for (size_t size : {size_t(2176), size_t(4000)}) {
    std::vector<void *> batch;
    for (int i = 0; i < 64; ++i) {
      batch.push_back(alloc(size));
    }
    for (void *p : batch) {
      release(p);
    }
    for (int i = 63; i >= 0; --i) {
      NTEST_CHECK_EQ_MSG(alloc(size), batch[size_t(i)], "size=", size, " ",
                         "i=", i);
    }
    for (void *p : batch) {
      release(p);
    }
  }
}

// A batch that fits the row of recycled slots comes back whole, the newest
// slot first.
NTEST_F(Heap, "Heap.BatchesThatFitTheRowComeBackWhole") {
  for (size_t size : {size_t(8192), size_t(65537)}) {
    std::vector<void *> batch;
    for (int round = 0; round < 3; ++round) {
      batch.clear();
      for (int i = 0; i < 32; ++i) {
        batch.push_back(alloc(size));
      }
      for (void *p : batch) {
        release(p);
      }
    }
    for (int i = 31; i >= 0; --i) {
      NTEST_CHECK_EQ_MSG(alloc(size), batch[size_t(i)], "size=", size, " ",
                         "i=", i);
    }
    for (void *p : batch) {
      release(p);
    }
  }
}

// A row that has deepened and is then given back begins again where every row
// does, and deepens once more: the batch is held whole each time, whatever the
// number of rounds in between.
NTEST_F(Heap, "Heap.ARowGivenBackDeepensAgain") {
  std::vector<void *> batch(1000);
  for (int cycle = 0; cycle < 3; ++cycle) {
    for (int round = 0; round < 8; ++round) {
      for (void *&p : batch) {
        p = alloc(48);
        NTEST_REQUIRE_NE(p, nullptr);
        memset(p, cycle, 48);
      }
      for (void *p : batch) {
        release(p);
      }
    }
    for (size_t i = batch.size(); i-- > 0;) {
      NTEST_REQUIRE_EQ_MSG(alloc(48), batch[i], "cycle=", cycle, " ", "i=", i);
    }
    for (void *p : batch) {
      release(p);
    }
    nalloc_heap_collect(heap);
  }
}

// Giving back the pages of a deep row leaves the rows of the other classes
// alone: the slots on the largest class's row come back after the smallest
// class's deep row is drained.
NTEST_F(Heap, "Heap.DrainingADeepRowLeavesOtherRowsIntact") {
  std::thread([&] { // a slot of its own
    std::vector<void *> big;
    for (int i = 0; i < 5; ++i) {
      big.push_back(alloc(MAX_FIXED));
    }
    void *kept = big.back(); // keeps the span
    big.pop_back();
    for (void *p : big) {
      release(p); // onto the largest class's row
    }
    std::vector<void *> small(4096);
    std::mt19937 order(7);
    for (int round = 0; round < 8; ++round) { // the row deepens
      for (void *&p : small) {
        p = alloc(16);
      }
      std::shuffle(small.begin(), small.end(), order);
      for (void *p : small) {
        release(p);
      }
    }
    nalloc_heap_collect(heap); // drains every row
    std::set<void *> again;
    for (size_t i = 0; i < big.size(); ++i) {
      again.insert(alloc(MAX_FIXED));
    }
    NTEST_CHECK_EQ(again, std::set<void *>(big.begin(), big.end()));
    for (void *p : again) {
      release(p);
    }
    release(kept);
  })
      .join();
}

// A batch of small objects freed in any order comes back exactly reversed
// once the row has deepened to hold it, a doubling for each round in which
// the slots ran out and then overflowed: nothing was looked up in a span.
NTEST_F(Heap, "Heap.ASmallBatchFreedInAnyOrderComesBackReversedOnceLearned") {
  std::vector<void *> batch;
  std::mt19937 random(7);
  for (int round = 0; round < 8; ++round) {
    batch.clear();
    for (int i = 0; i < 1000; ++i) {
      batch.push_back(alloc(48));
    }
    std::shuffle(batch.begin(), batch.end(), random);
    for (void *p : batch) {
      release(p);
    }
  }
  for (size_t i = batch.size(); i-- > 0;) {
    NTEST_CHECK_EQ_MSG(alloc(48), batch[i], "i=", i);
  }
  for (void *p : batch) {
    release(p);
  }
}

// Big slots that stay free through three passes over their class give their
// pages back, and the ones in use are untouched. Refills of other classes make
// the passes.
NTEST_F(Heap, "Heap.BigSlotsThatStayFreeGiveTheirPagesBack") {
  const size_t size = 300000;
  std::vector<void *> live, freed;
  for (int i = 0; i < 40; ++i) {
    auto *slot = static_cast<char *>(alloc(size));
    NTEST_REQUIRE_NE(slot, nullptr);
    memset(slot, i + 1, size);
    (i % 5 == 0 ? live : freed).push_back(slot);
  }
  for (void *slot : freed) {
    release(slot);
  }
  std::vector<void *> small;
  for (int i = 0; i < 1000000;
       ++i) { // refills: several passes over every class
    small.push_back(alloc(16));
    NTEST_REQUIRE_NE(small.back(), nullptr);
  }
  size_t pages = 0;
  for (void *slot : freed) {
    pages += resident(slot, size);
  }
  NTEST_CHECK_LT(pages, freed.size() * (size / PAGE) / 4);
  for (size_t i = 0; i < live.size(); ++i) {
    auto *slot = static_cast<char *>(live[i]);
    NTEST_CHECK_EQ(slot[0], char(i * 5 + 1));
    NTEST_CHECK_EQ(slot[size - 1], char(i * 5 + 1));
  }
  for (void *p : small) {
    release(p);
  }
  for (void *slot : live) {
    release(slot);
  }
  auto *again = static_cast<char *>(alloc(size)); // a released slot is usable
  NTEST_REQUIRE_NE(again, nullptr);
  memset(again, 7, size);
  release(again);
}

// A big slot whose pages went back, taken again by an aligned request, used and
// freed, gives its pages back again once it stays free. A live slot keeps the
// span; refills of another class make the passes.
NTEST_F(Heap, "Heap.AlignedBigSlotsGiveTheirPagesBackEveryTime") {
  const size_t size = std::max<size_t>(8192, 2 * PAGE); // two pages at least
  std::vector<void *> small;
  auto passes = [&] {
    for (int i = 0; i < 1 << 18; ++i) {
      small.push_back(alloc(16));
      NTEST_REQUIRE_NE(small.back(), nullptr);
    }
  };
  std::vector<char *> slots;
  for (int i = 0; i < 8; ++i) {
    slots.push_back(
        static_cast<char *>(nalloc_heap_aligned_alloc(heap, size, size)));
    NTEST_REQUIRE_NE(slots.back(), nullptr);
    memset(slots.back(), 1, size);
  }
  for (size_t i = 1; i < slots.size(); ++i) {
    release(slots[i]);
  }
  passes();
  for (size_t i = 1; i < slots.size(); ++i) {
    NTEST_CHECK_EQ_MSG(resident(slots[i], size), 0U, "i=", i);
  }
  auto *again =
      static_cast<char *>(nalloc_heap_aligned_alloc(heap, size, size));
  NTEST_REQUIRE_EQ(again, slots[1]);
  memset(again, 2, size);
  release(again);
  passes();
  NTEST_CHECK_EQ(resident(again, size), 0U);
  for (void *p : small) {
    release(p);
  }
  release(slots[0]);
}

// A container filled and drained over and over reuses the memory it had:
// slots freed in order go back a word at a time, and the next round takes them
// again without opening spans.
NTEST_F(Heap, "Heap.SmallObjectsFilledAndDrainedAreTakenAgain") {
  for (int count : {65536, 200000}) {
    std::vector<void *> batch;
    for (int round = 0; round < 10; ++round) {
      batch.clear();
      for (int i = 0; i < count; ++i) {
        batch.push_back(alloc(32));
      }
      for (void *p : batch) {
        release(p);
      }
    }
    std::set<void *> first(batch.begin(), batch.end());
    batch.clear();
    for (int i = 0; i < count; ++i) {
      batch.push_back(alloc(32));
    }
    size_t common = 0;
    for (void *p : batch) {
      common += first.count(p);
    }
    NTEST_CHECK_GT_MSG(common, size_t(count) / 100 * 99, "count=", count);
    for (void *p : batch) {
      release(p);
    }
  }
}

NTEST_F(Heap, "Heap.TrimmingADeepClassLeavesTheNextClassItsSlots") {
  std::vector<void *> batch, kept;
  for (int round = 0; round < 40; ++round) {
    batch.clear();
    for (int i = 0; i < 65536; ++i) {
      batch.push_back(alloc(16));
    }
    for (void *p : batch) {
      release(p);
    }
  }
  for (int i = 0; i < 100; ++i) {
    kept.push_back(alloc(32));
  }
  for (void *p : kept) {
    release(p);
  }
  std::vector<void *> spans; // a slow path per span: the rotation of 56 classes
                             // comes round to 16 bytes
  for (int i = 0; i < 16 * 2 * 56; ++i) {
    spans.push_back(alloc(8192));
  }
  for (void *p : spans) {
    release(p);
  }
  std::vector<void *> again; // the kept slots, recycled or in their span
  for (size_t i = 0; i < kept.size(); ++i) {
    again.push_back(alloc(32));
  }
  std::sort(kept.begin(), kept.end());
  std::sort(again.begin(), again.end());
  NTEST_CHECK_EQ(again, kept);
  for (void *p : again) {
    release(p);
  }
}

// A shrink keeps the object where it is, unless it falls far below its slot.
NTEST_F(Heap, "Heap.AShrinkThatKeepsMoreThanAQuarterStaysWhereItIs") {
  for (size_t size : {size_t(3000), size_t(70000), size_t(300000)}) {
    char *object = static_cast<char *>(alloc(size));
    memset(object, 0x31, size);
    size_t capacity = usable(object);
    NTEST_CHECK_EQ_MSG(nalloc_heap_realloc(heap, object, size / 2 + 1), object,
                       "size=", size);
    NTEST_CHECK_EQ_MSG(nalloc_heap_realloc(heap, object, capacity / 4 + 1),
                       object, "size=", size);
    NTEST_CHECK_EQ(usable(object), capacity);
    release(object);
  }
}

// One that falls below a quarter of its slot moves to a slot of its size, with
// its contents, and the old slot is the next one taken.
NTEST_F(Heap, "Heap.AnObjectThatShrinksFarMovesToASlotOfItsSize") {
  for (size_t size : {size_t(5000), size_t(70000), size_t(300000)}) {
    char *object = static_cast<char *>(alloc(size));
    memset(object, 0x42, size);
    char *small = static_cast<char *>(nalloc_heap_realloc(heap, object, 100));
    NTEST_REQUIRE_NE(small, nullptr);
    NTEST_CHECK_NE_MSG(small, object, "size=", size);
    NTEST_CHECK_LE_MSG(usable(small), 128U, "size=", size);
    NTEST_CHECK_EQ_MSG(std::count(small, small + 100, 0x42), 100,
                       "size=", size);
    NTEST_CHECK_EQ_MSG(alloc(size), object,
                       "size=", size); // the slot it left is free
    release(object);
    release(small);
  }
}

// A large run gives back its tail blocks, in place, while it stays above half a
// block, and the blocks are free for others and, past the delay, not resident.
NTEST_F(Heap, "Heap.ALargeRunThatShrinksGivesItsTailBack") {
  const size_t size =
      3 << 20; // under the 8 MiB after which runs ask for huge pages
  char *run = static_cast<char *>(alloc(size));
  memset(run, 0x55, size);
  char *kept =
      static_cast<char *>(nalloc_heap_realloc(heap, run, (1 << 20) + 5));
  NTEST_CHECK_EQ(kept, run);
  NTEST_CHECK_LE(usable(kept), size_t(1 << 20) + BLOCK);
  NTEST_CHECK_EQ(kept[(1 << 20) + 4], 0x55);
  nalloc_heap_retain(heap, 0);
  NTEST_CHECK_EQ(resident(kept + (2 << 20), 1 << 20), 0U);
  NTEST_CHECK_GT(resident(kept, 1 << 20), 0U);
  NTEST_CHECK_EQ(alloc(1 << 20),
                 kept + usable(kept)); // the tail is free to take
  release(kept);
}

// A run that shrinks to little moves to a slot, and the run goes back.
NTEST_F(Heap, "Heap.ALargeRunThatShrinksToLittleMovesToASlot") {
  const size_t size = 2 << 20;
  char *run = static_cast<char *>(alloc(size));
  memset(run, 0x66, size);
  char *small = static_cast<char *>(nalloc_heap_realloc(heap, run, 3000));
  NTEST_REQUIRE_NE(small, nullptr);
  NTEST_CHECK_NE(small, run);
  NTEST_CHECK_LE(usable(small), 3200U);
  NTEST_CHECK_EQ(std::count(small, small + 3000, 0x66), 3000);
  nalloc_heap_retain(heap, 0);
  NTEST_CHECK_EQ(resident(run, size), 0U);
  release(small);
}

// Objects that grew into several slots shrink like any other, and leave every
// slot of theirs free; another thread's object is moved, not trimmed.
NTEST_F(Heap, "Heap.GrownObjectsShrinkAndOtherThreadsObjectsAreMoved") {
  const size_t first = 70000;
  char *object = static_cast<char *>(alloc(first));
  const size_t stride = usable(object);
  memset(object, 0x77, first);
  object = static_cast<char *>(nalloc_heap_realloc(heap, object, 5 * first));
  NTEST_REQUIRE_GT(usable(object), 4 * stride);
  char *small = static_cast<char *>(nalloc_heap_realloc(heap, object, 200));
  NTEST_REQUIRE_NE(small, nullptr);
  NTEST_CHECK_EQ(small[199], 0x77);
  std::set<uintptr_t> seen; // all its slots are single slots again
  std::vector<void *> all;
  for (int i = 0; i < 16; ++i) {
    all.push_back(alloc(first));
    NTEST_CHECK_EQ(usable(all.back()), stride);
    seen.insert(reinterpret_cast<uintptr_t>(all.back()));
  }
  NTEST_CHECK_EQ(seen.size(), 16U);
  for (void *pointer : all) {
    release(pointer);
  }
  release(small);
  char *theirs = nullptr;
  std::thread([&] {
    theirs = static_cast<char *>(alloc(first));
    memset(theirs, 0x88, first);
    theirs = static_cast<char *>(nalloc_heap_realloc(heap, theirs, 3 * first));
    nalloc_heap_detach(heap);
  }).join();
  char *mine = static_cast<char *>(nalloc_heap_realloc(heap, theirs, 100));
  NTEST_REQUIRE_NE(mine, nullptr);
  NTEST_CHECK_NE(mine, theirs);
  NTEST_CHECK_EQ(static_cast<unsigned char>(mine[99]), 0x88);
  release(mine);
}

NTEST_F(Heap, "Heap.LargeRunIsKeptForTheNextRequestOfItsSize") {
  void *first = alloc(3 * BLOCK + 1);
  release(first);
  NTEST_CHECK_EQ(alloc(3 * BLOCK + 1), first);
}

NTEST_F(Heap, "Heap.FreshSlotsAndLargeRunsAreNeverTouched") {
  std::vector<void *> objects;
  for (int i = 0; i < 100; ++i) {
    objects.push_back(alloc(16));
  }
  NTEST_CHECK_EQ(resident(objects[0], 100 * 16), 0U);
  void *large = alloc(16 * BLOCK);
  NTEST_REQUIRE_NE(large, nullptr);
  NTEST_CHECK_EQ(resident(large, 16 * BLOCK), 0U);
  release(large);
  for (void *pointer : objects) {
    release(pointer);
  }
}

NTEST_F(Heap, "Heap.RollingLifetimesKeepTheirContents") {
  constexpr size_t slots = 512;
  std::vector<unsigned char *> live(slots, nullptr);
  std::vector<size_t> length(slots, 0);
  uint32_t seed = 7;
  for (int step = 0; step < 300000; ++step) {
    size_t k = next(&seed) % slots;
    if (live[k] != nullptr) {
      for (size_t o = 0; o < length[k]; o += 509) {
        NTEST_REQUIRE_EQ_MSG(live[k][o], static_cast<unsigned char>(k),
                             "step=", step);
      }
      NTEST_REQUIRE_EQ(live[k][length[k] - 1], static_cast<unsigned char>(k));
      release(live[k]);
    }
    uint32_t r = next(&seed);
    size_t size = r % 16 == 0  ? 1 + r % (3 * MAX_FIXED)
                  : r % 4 == 0 ? 1 + r % 9000
                               : 1 + r % 300;
    live[k] = static_cast<unsigned char *>(alloc(size));
    NTEST_REQUIRE_NE(live[k], nullptr);
    length[k] = size;
    for (size_t o = 0; o < size; o += 509) {
      live[k][o] = static_cast<unsigned char>(k);
    }
    live[k][size - 1] = static_cast<unsigned char>(k);
  }
  for (unsigned char *pointer : live) {
    release(pointer);
  }
}

NTEST_F(Heap, "Heap.CallocZerosExactlyTheRequestAndChecksOverflow") {
  for (size_t bytes : {size_t(24), size_t(4000), 2 * MAX_FIXED}) {
    void *dirty = alloc(bytes);
    memset(dirty, 0xff, bytes);
    release(dirty);
    unsigned char *pointer =
        static_cast<unsigned char *>(nalloc_heap_calloc(heap, 1, bytes));
    NTEST_REQUIRE_NE(pointer, nullptr);
    NTEST_CHECK_EQ(std::count(pointer, pointer + bytes, 0),
                   static_cast<ptrdiff_t>(bytes));
    release(pointer);
  }
  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_calloc(heap, SIZE_MAX / 2, 3), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
  errno = 0;
  constexpr size_t factor = size_t{1} << 32;
  NTEST_CHECK_EQ(nalloc_heap_calloc(heap, factor, factor), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
}

NTEST_F(Heap, "Heap.ReallocKeepsContentsAndCapacity") {
  NTEST_CHECK_NE(nalloc_heap_realloc(heap, nullptr, 10), nullptr);
  unsigned char *pointer = static_cast<unsigned char *>(alloc(100));
  size_t capacity = usable(pointer);
  memset(pointer, 0x33, 100);
  NTEST_CHECK_EQ(nalloc_heap_realloc(heap, pointer, capacity), pointer); // fits
  NTEST_CHECK_EQ(nalloc_heap_realloc(heap, pointer, 1),
                 pointer); // shrink keeps it
  for (size_t size :
       {capacity + 1, size_t(5000), size_t(300000), 2 * MAX_FIXED}) {
    pointer =
        static_cast<unsigned char *>(nalloc_heap_realloc(heap, pointer, size));
    NTEST_REQUIRE_NE(pointer, nullptr);
    NTEST_REQUIRE_EQ(std::count(pointer, pointer + 100, 0x33), 100);
  }
  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_realloc(heap, pointer, SIZE_MAX / 2), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
  NTEST_CHECK_EQ(std::count(pointer, pointer + 100, 0x33), 100);  // untouched
  NTEST_CHECK_EQ(nalloc_heap_realloc(heap, pointer, 0), nullptr); // frees
}

NTEST_F(Heap, "Heap.LargeRunsGrowInPlaceWhenTheBlocksAfterThemAreFree") {
  const size_t first = 10 * BLOCK;
  char *run = static_cast<char *>(alloc(first));
  memset(run, 0x42, first);
  char *grown = static_cast<char *>(nalloc_heap_realloc(heap, run, 25 * BLOCK));
  NTEST_CHECK_EQ(grown, run);
  NTEST_CHECK_GE(usable(grown), 25 * BLOCK);
  NTEST_CHECK_EQ(std::count(grown, grown + first, 0x42),
                 static_cast<ptrdiff_t>(first));
  memset(grown, 0x24, 25 * BLOCK);
  // With another run right behind it, growing moves the contents instead.
  char *blocker = static_cast<char *>(alloc(9 * BLOCK));
  NTEST_REQUIRE_EQ(blocker, grown + 25 * BLOCK);
  char *moved =
      static_cast<char *>(nalloc_heap_realloc(heap, grown, 40 * BLOCK));
  NTEST_REQUIRE_NE(moved, nullptr);
  NTEST_CHECK_NE(moved, grown);
  NTEST_CHECK_EQ(std::count(moved, moved + 25 * BLOCK, 0x24),
                 static_cast<ptrdiff_t>(25 * BLOCK));
  release(moved);
  release(blocker);
}

// An object of a big class grows in place while the slots after it are free,
// as a run of slots of its span, and gives them all back when it is freed.
NTEST_F(Heap, "Heap.ABigSlotGrowsInPlaceIntoTheSlotsAfterIt") {
  const size_t first = 70000;
  char *slot = static_cast<char *>(alloc(first));
  const size_t stride = usable(slot);
  memset(slot, 0x42, first);
  char *grown = slot;
  for (size_t size = 2 * first; size <= 8 * first; size *= 2) {
    grown = static_cast<char *>(nalloc_heap_realloc(heap, grown, size));
    NTEST_CHECK_EQ_MSG(grown, slot, "size=", size);
    NTEST_CHECK_GE(usable(grown), size);
    NTEST_CHECK_EQ(usable(grown) % stride, 0U);
  }
  NTEST_CHECK_EQ(std::count(grown, grown + first, 0x42),
                 static_cast<ptrdiff_t>(first));
  release(grown);
  std::set<uintptr_t> seen; // every slot is a slot of one again
  std::vector<void *> all;
  for (int i = 0; i < 16; ++i) {
    all.push_back(alloc(first));
    NTEST_CHECK_EQ(usable(all.back()), stride);
    seen.insert(reinterpret_cast<uintptr_t>(all.back()));
  }
  NTEST_CHECK_EQ(seen.size(), 16U);
  for (void *pointer : all) {
    release(pointer);
  }
}

// An object that ends its span cannot grow: it moves, and its slot stays out
// of use until the span is empty, so that it is not handed out to fail again.
NTEST_F(
    Heap,
    "Heap.AnObjectAtTheEndOfASpanMovesAndItsSlotIsKeptUntilTheSpanIsEmpty") {
  const size_t size = 70000;
  std::set<uintptr_t> spans;
  for (int round = 0; round < 50; ++round) {
    std::vector<char *> objects;
    for (int i = 0; i < 40; ++i) {
      auto *object = static_cast<char *>(alloc(size));
      memset(object, i + 1, size);
      object =
          static_cast<char *>(nalloc_heap_realloc(heap, object, 2 * size + 1));
      NTEST_REQUIRE_NE(object, nullptr);
      NTEST_CHECK_EQ(object[0], char(i + 1));
      NTEST_CHECK_EQ(object[size - 1], char(i + 1));
      objects.push_back(object);
      spans.insert(reinterpret_cast<uintptr_t>(object) / (size_t(1) << 22));
    }
    for (char *object : objects) {
      release(object);
    }
  }
  NTEST_CHECK_LE(spans.size(), 40U); // the same memory, round after round
}

// Objects of several slots freed by another thread, or by nobody, leave nothing
// behind, and another thread's object is copied, not extended.
NTEST_F(Heap, "Heap.ObjectsOfSeveralSlotsAreFreedByOtherThreadsAndReused") {
  const size_t size = 20000;
  std::set<uintptr_t> seen;
  for (int round = 0; round < 30; ++round) {
    std::vector<char *> objects(24);
    std::thread owner([&] {
      for (char *&object : objects) {
        object = static_cast<char *>(alloc(size));
        memset(object, 7, size);
        object =
            static_cast<char *>(nalloc_heap_realloc(heap, object, 3 * size));
        NTEST_REQUIRE_NE(object, nullptr);
        memset(object + size, 9, 2 * size);
      }
      std::thread other([&] {
        for (size_t i = 0; i < objects.size(); i += 2) {
          release(objects[i]); // a run of slots posted back
        }
        for (size_t i = 1; i < objects.size(); i += 2) {
          char *moved = static_cast<char *>(
              nalloc_heap_realloc(heap, objects[i], 6 * size));
          NTEST_REQUIRE_NE(moved, nullptr);
          NTEST_CHECK_EQ(moved[0], 7);
          NTEST_CHECK_EQ(moved[3 * size - 1], 9);
          release(moved);
        }
      });
      other.join();
      nalloc_heap_collect(heap);
      nalloc_heap_detach(heap);
    });
    owner.join();
    for (char *object : objects) {
      seen.insert(reinterpret_cast<uintptr_t>(object));
    }
  }
  NTEST_CHECK_LE(seen.size(), 24U * 4);
}

// Another thread asks the size of an object it holds and grows it while the
// span's owner grows its own objects in place for the first time in that span:
// a data race under the thread sanitizer if either reads what the other writes.
NTEST_F(Heap, "Heap.OthersSizeAndGrowTheirObjectsWhileTheOwnerGrowsInPlace") {
  for (size_t size : {3000U, 5000U, 20000U}) {
    auto *theirs = static_cast<char *>(alloc(size)); // in a span not yet grown
    memset(theirs, 3, size);
    std::thread other([&] {
      for (int i = 0; i < 100; ++i) {
        NTEST_CHECK_GE(usable(theirs), size);
      }
      char *moved =
          static_cast<char *>(nalloc_heap_realloc(heap, theirs, 4 * size));
      NTEST_REQUIRE_NE(moved, nullptr);
      NTEST_CHECK_EQ(moved[size - 1], 3);
      NTEST_CHECK_GE(usable(moved), 4 * size);
      release(moved);
    });
    std::vector<char *> mine;
    for (int i = 0; i < 4; ++i) {
      auto *object = static_cast<char *>(alloc(size));
      NTEST_REQUIRE_NE(object, nullptr);
      NTEST_CHECK_EQ(nalloc_heap_realloc(heap, object, 2 * size), object);
      NTEST_CHECK_GE(usable(object), 2 * size);
      mine.push_back(object);
    }
    other.join();
    for (char *object : mine) {
      release(object);
    }
  }
}

// Objects of several slots in a span their thread left: the spans are
// abandoned with them, and the others free them and use the spans.
NTEST_F(Heap,
        "Heap.ObjectsOfSeveralSlotsInAbandonedSpansAreFreedAndTheSpansReused") {
  const size_t size = 20000;
  std::set<uintptr_t> seen;
  for (int round = 0; round < 20; ++round) {
    std::vector<char *> objects(40);
    std::thread([&] {
      for (char *&object : objects) {
        object = static_cast<char *>(alloc(size));
        object =
            static_cast<char *>(nalloc_heap_realloc(heap, object, 2 * size));
        memset(object, 5, 2 * size);
      }
    }).join();
    for (char *object : objects) {
      NTEST_CHECK_EQ(object[2 * size - 1], 5);
      seen.insert(reinterpret_cast<uintptr_t>(object));
      release(object);
    }
  }
  NTEST_CHECK_LE(seen.size(), 40U * 4);
}

// Threads grow, shrink and hand objects to each other at random, and every
// object holds its own pattern throughout.
// The usable ranges of the live objects of a test: one that overlaps another is
// a slot handed out twice.
class Ranges {
public:
  void add(const void *pointer, size_t bytes) {
    std::lock_guard<std::mutex> guard(lock_);
    auto at = reinterpret_cast<uintptr_t>(pointer);
    auto after = live_.lower_bound(at);
    NTEST_CHECK_MSG(after == live_.end() || after->first >= at + bytes,
                    "pointer=", pointer, " overlaps the object after it");
    NTEST_CHECK_MSG(after == live_.begin() ||
                        std::prev(after)->first + std::prev(after)->second <=
                            at,
                    "pointer=", pointer, " overlaps the object before it");
    live_[at] = bytes;
  }
  void remove(const void *pointer) {
    std::lock_guard<std::mutex> guard(lock_);
    live_.erase(reinterpret_cast<uintptr_t>(pointer));
  }

private:
  std::mutex lock_;
  std::map<uintptr_t, size_t> live_;
};

// One thread's objects for the test below, each filled with its own byte.
struct Growers {
  nalloc_heap *heap;
  Ranges ranges;
  std::array<std::atomic<char *>, 256> shared{};
};

struct Owned {
  char *pointer = nullptr;
  size_t size = 0;
  unsigned char tag = 0;
};

static void grower_new(Growers &g, Owned &o, uint32_t *seed) {
  o.size = 1000 + next(seed) % 60000;
  o.pointer = static_cast<char *>(nalloc_heap_alloc(g.heap, o.size));
  NTEST_REQUIRE_NE(o.pointer, nullptr);
  g.ranges.add(o.pointer, nalloc_heap_usable_size(g.heap, o.pointer));
  o.tag = static_cast<unsigned char>(next(seed));
  memset(o.pointer, o.tag, o.size);
}

static void grower_resize(Growers &g, Owned &o, uint32_t *seed) {
  size_t wanted = 500 + next(seed) % 200000;
  g.ranges.remove(o.pointer);
  auto *moved =
      static_cast<char *>(nalloc_heap_realloc(g.heap, o.pointer, wanted));
  NTEST_REQUIRE_NE(moved, nullptr);
  g.ranges.add(moved, nalloc_heap_usable_size(g.heap, moved));
  NTEST_REQUIRE_EQ(static_cast<unsigned char>(moved[0]), o.tag);
  NTEST_REQUIRE_EQ(
      static_cast<unsigned char>(moved[std::min(o.size, wanted) - 1]), o.tag);
  o.pointer = moved;
  o.size = wanted;
  memset(o.pointer, o.tag, o.size);
}

static void grower_hand_over(Growers &g, Owned &o, uint32_t *seed) {
  char *other = g.shared[next(seed) % g.shared.size()].exchange(
      o.pointer, std::memory_order_acq_rel);
  o.pointer = nullptr;
  if (other != nullptr) { // what another thread left: its size is not known
    g.ranges.remove(other);
    nalloc_heap_free(g.heap, other);
  }
}

static void grower_run(Growers &g, int index) {
  constexpr int objects = 64, steps = 20000;
  uint32_t seed = 0x9e3779b9U * static_cast<uint32_t>(index + 1);
  std::vector<Owned> mine(objects);
  for (int step = 0; step < steps && !::ntest::detail::stopped(); ++step) {
    Owned &o = mine[next(&seed) % objects];
    if (o.pointer == nullptr) {
      grower_new(g, o, &seed);
      continue;
    }
    NTEST_REQUIRE_EQ(static_cast<unsigned char>(o.pointer[0]), o.tag);
    NTEST_REQUIRE_EQ(static_cast<unsigned char>(o.pointer[o.size - 1]), o.tag);
    unsigned action = next(&seed) % 8;
    if (action < 4) {
      grower_resize(g, o, &seed);
    } else if (action < 6) {
      grower_hand_over(g, o, &seed);
    } else {
      g.ranges.remove(o.pointer);
      nalloc_heap_free(g.heap, o.pointer);
      o.pointer = nullptr;
    }
  }
  for (Owned &o : mine) {
    if (o.pointer != nullptr) {
      g.ranges.remove(o.pointer);
      nalloc_heap_free(g.heap, o.pointer);
    }
  }
  nalloc_heap_detach(g.heap);
}

// Threads grow, shrink and hand objects to each other at random, and every
// object holds its own pattern and its own memory throughout.
NTEST_F(Heap, "Heap.ObjectsThatGrowAreIntactUnderThreadsHandingThemOver") {
  Growers g{heap, {}, {}};
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back(grower_run, std::ref(g), t);
  }
  for (auto &worker : workers) {
    worker.join();
  }
  for (auto &slot : g.shared) {
    if (char *pointer = slot.exchange(nullptr)) {
      nalloc_heap_free(heap, pointer);
    }
  }
}

NTEST_F(Heap, "Heap.AlignedAllocationHonorsEveryAlignment") {
  std::vector<void *> live;
  for (size_t alignment = 1; alignment <= (1U << 20); alignment *= 2) {
    for (size_t size : {size_t(0), size_t(1), size_t(100), size_t(4096),
                        size_t(70000), size_t(600000)}) {
      void *pointer = nalloc_heap_aligned_alloc(heap, alignment, size);
      NTEST_REQUIRE_NE_MSG(pointer, nullptr, "alignment=", alignment, " ",
                           "size=", size);
      NTEST_REQUIRE_EQ(reinterpret_cast<uintptr_t>(pointer) % alignment, 0U);
      const size_t minimum = std::max<size_t>(size, 1);
      NTEST_REQUIRE_GE(usable(pointer), minimum);
      live.push_back(pointer);
    }
  }
  void *huge = nalloc_heap_aligned_alloc(heap, size_t(1) << 30, 1);
  NTEST_REQUIRE_NE(huge, nullptr);
  NTEST_CHECK_EQ(reinterpret_cast<uintptr_t>(huge) % (size_t(1) << 30), 0U);
  live.push_back(huge);
  for (void *pointer : live) {
    release(pointer);
  }
}

NTEST_F(Heap, "Heap.AlignedRequestsValidateTheAlignment") {
  for (size_t alignment : {size_t(0), size_t(3), size_t(24)}) {
    errno = 0;
    NTEST_CHECK_EQ(nalloc_heap_aligned_alloc(heap, alignment, 8), nullptr);
    NTEST_CHECK_EQ(errno, EINVAL);
  }
  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_aligned_alloc(heap, size_t(1) << 31, 8), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
}

NTEST_F(Heap, "Heap.FailuresSetENOMEMAndLeaveTheHeapUsable") {
  for (size_t size : {SIZE_MAX, SIZE_MAX / 2, size_t(1) << 40}) {
    errno = 0;
    NTEST_CHECK_EQ_MSG(alloc(size), nullptr, "size=", size);
    NTEST_CHECK_EQ(errno, ENOMEM);
  }
  void *pointer = alloc(100);
  NTEST_CHECK_NE(pointer, nullptr);
  release(pointer);
}

NTEST_F(Heap, "Heap.NullIsIgnoredAndUsableSizeOfNullIsZero") {
  release(nullptr);
  NTEST_CHECK_EQ(usable(nullptr), 0U);
  int local;
  release(&local); // not this heap's: ignored
}

// Frees from another thread reach the owner and come back for reuse: with the
// blocks reused, the address range of many rounds stays about one round's size.
static void remote_rounds(nalloc_heap *heap, size_t size, size_t count,
                          int rounds) {
  std::set<uintptr_t> seen;
  for (int round = 0; round < rounds; ++round) {
    std::vector<void *> objects(count);
    std::thread owner([&] {
      for (void *&pointer : objects) {
        pointer = nalloc_heap_alloc(heap, size);
        NTEST_REQUIRE_NE(pointer, nullptr);
        *static_cast<char *>(pointer) = 1;
      }
      // Stay registered until the others have freed, then collect what they
      // posted.
      std::thread other([&] {
        for (void *pointer : objects) {
          nalloc_heap_free(heap, pointer);
        }
      });
      other.join();
      nalloc_heap_collect(heap);
      nalloc_heap_detach(heap);
    });
    owner.join();
    for (void *pointer : objects) {
      seen.insert(reinterpret_cast<uintptr_t>(pointer));
    }
  }
  NTEST_CHECK_LE_MSG(seen.size(), 4 * count, "size=", size);
}

NTEST_F(Heap, "Heap.RemoteFreesAreReusedSmallBigAndLarge") {
  remote_rounds(heap, 16, 6000, 20); // more than one span of returned bits
  remote_rounds(heap, 48, 5000, 20);
  remote_rounds(heap, 3000, 500, 20);
  remote_rounds(heap, 40000, 100, 20);
  remote_rounds(heap, 3 * MAX_FIXED, 4, 20);
}

// A thread registered in the heap gathers its frees of another thread's slots
// that fall in one word and posts them together, when it frees into another
// word, on its slow path, on collect and at exit. Until then the owner cannot
// take them back.
NTEST_F(Heap, "Heap.GatheredRemoteFreesArePostedTogether") {
  std::vector<void *> objects(
      64); // slots 0..63 of a fresh 16-byte span: one word
  for (void *&p : objects) {
    p = alloc(16);
  }
  std::atomic<int> step = 0;
  std::thread other([&] {
    void *own = nalloc_heap_alloc(heap, 16); // a record to gather in
    for (void *p : objects) {
      nalloc_heap_free(heap, p);
    }
    step = 1;
    while (step != 2) {
      std::this_thread::yield();
    }
    nalloc_heap_collect(heap); // posts the gathered word
    nalloc_heap_free(heap, own);
    nalloc_heap_detach(heap);
  });
  while (step != 1) {
    std::this_thread::yield();
  }
  nalloc_heap_collect(heap);
  std::set<void *> freed(objects.begin(), objects.end()), fresh;
  for (int i = 0; i < 64; ++i) {
    fresh.insert(alloc(16));
  }
  for (void *p : fresh) {
    NTEST_CHECK_EQ(freed.count(p), 0U); // still gathered by the other thread
  }
  step = 2;
  other.join();
  nalloc_heap_collect(heap);
  std::set<void *> again;
  for (int i = 0; i < 64; ++i) {
    again.insert(alloc(16));
  }
  NTEST_CHECK_EQ(again, freed);
  for (void *p : fresh) {
    release(p);
  }
  for (void *p : again) {
    release(p);
  }
}

NTEST_F(Heap, "Heap.ThreadsThatExitLeaveSpansForOthersToAdopt") {
  std::set<uintptr_t> seen;
  std::vector<void *> objects(200);
  for (int round = 0; round < 40; ++round) {
    std::thread([&] {
      for (void *&pointer : objects) {
        pointer = alloc(round % 2 == 0 ? 96 : 5000);
      }
    }).join(); // exits with every object live: its spans are abandoned
    for (void *pointer : objects) {
      seen.insert(reinterpret_cast<uintptr_t>(pointer));
      release(pointer);
    }
    // These allocations adopt the abandoned spans and find them empty.
    void *pointer = alloc(round % 2 == 0 ? 96 : 5000);
    release(pointer);
    nalloc_heap_collect(heap);
  }
  NTEST_CHECK_LE(seen.size(), 3 * objects.size());
}

// A thread exits holding its objects, so its groups go back while its spans
// still name them. A thread that only frees posts those objects through the
// spans' old groups while another thread opens spans of several classes and
// takes the same groups again. The next owner adopts the spans and finds every
// slot back.
NTEST_F(Heap, "Heap.LateFreesIntoAbandonedSpansMeetTheirGroupsReused") {
  std::set<uintptr_t> seen;
  std::vector<void *> objects(2048);
  for (int round = 0; round < 40; ++round) {
    std::thread([&] {
      for (void *&pointer : objects) {
        pointer = alloc(48);
        NTEST_REQUIRE_NE(pointer, nullptr);
        seen.insert(reinterpret_cast<uintptr_t>(pointer));
      }
    }).join();
    std::thread freer([&] {
      for (void *pointer : objects) {
        release(pointer);
      }
    });
    std::thread opener([&] {
      void *pointers[64];
      for (size_t c = 0; c < 8; ++c) {
        for (void *&pointer : pointers) {
          pointer = alloc((size_t(64) << c) + 16);
        }
        for (void *pointer : pointers) {
          release(pointer);
        }
      }
    });
    freer.join();
    opener.join();
  }
  NTEST_CHECK_LE(seen.size(), 3 * objects.size());
}

NTEST("SizedHeap.AThreadThatAllocatesLittleAdoptsOnlyTheSpansItNeeds") {
  nalloc_heap *heap = nalloc_heap_create(size_t(8) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  std::vector<void *> objects(400, nullptr), kept;
  for (int round = 0; round < 300; ++round) {
    std::thread([&] { // frees the last thread's objects and leaves its own
      for (void *&pointer : objects) {
        nalloc_heap_free(heap, pointer);
      }
      for (size_t i = 0; i < objects.size(); ++i) {
        objects[i] = nalloc_heap_alloc(heap, 16 + i * 37 % 1000);
      }
    })
        .join();
    NTEST_REQUIRE_NE_MSG(objects[0], nullptr, "round=", round);
    NTEST_REQUIRE_NE_MSG(objects.back(), nullptr, "round=", round);
    // This thread needs one class: it must not take the spans of the rest,
    // which it would never visit, and which the next thread needs.
    for (int i = 0; i < 40; ++i) {
      kept.push_back(nalloc_heap_alloc(heap, 64));
      NTEST_REQUIRE_NE_MSG(kept.back(), nullptr, "round=", round);
    }
  }
  for (void *pointer : kept) {
    nalloc_heap_free(heap, pointer);
  }
  for (void *pointer : objects) {
    nalloc_heap_free(heap, pointer);
  }
  NTEST_REQUIRE(nalloc_heap_detach(heap));
  NTEST_REQUIRE(nalloc_heap_destroy(heap));
}

NTEST("SizedHeap.ASpanOfOneClassIsCollectedBeforeAnotherIsAdopted") {
  nalloc_heap *heap = nalloc_heap_create(size_t(8) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  std::vector<void *> objects(2000, nullptr), mine;
  for (int round = 0; round < 1000; ++round) {
    std::thread([&] { // frees what the last one and this one's owner left
      for (void *&pointer : objects) {
        nalloc_heap_free(heap, pointer);
      }
      for (void *pointer : mine) {
        nalloc_heap_free(heap, pointer);
      }
      for (void *&pointer : objects) {
        pointer = nalloc_heap_alloc(heap, 48);
      }
    })
        .join(); // its spans of the class are full when they are abandoned
    mine.clear();
    // This thread's objects of the class come back from other threads. It
    // must collect the spans it holds before it takes another, or it holds
    // every span it took, full of returns it never sees.
    for (int i = 0; i < 200; ++i) {
      mine.push_back(nalloc_heap_alloc(heap, 48));
      NTEST_REQUIRE_NE_MSG(mine.back(), nullptr, "round=", round);
    }
    NTEST_REQUIRE_NE_MSG(objects.back(), nullptr, "round=", round);
  }
  for (void *pointer : mine) {
    nalloc_heap_free(heap, pointer);
  }
  for (void *pointer : objects) {
    nalloc_heap_free(heap, pointer);
  }
  NTEST_REQUIRE(nalloc_heap_detach(heap));
  NTEST_REQUIRE(nalloc_heap_destroy(heap));
}

NTEST_F(Heap, "Heap.EmptySpansGoToOtherClassesAfterCollectAndAfterIdling") {
  auto blocks = [](const std::vector<void *> &objects) {
    std::set<uintptr_t> set;
    for (void *pointer : objects) {
      set.insert(reinterpret_cast<uintptr_t>(pointer) / BLOCK);
    }
    return set;
  };
  auto overlap = [&](const std::set<uintptr_t> &a,
                     const std::set<uintptr_t> &b) {
    size_t common = 0;
    for (uintptr_t block : a) {
      common += b.count(block);
    }
    return common;
  };
  for (bool collect : {true, false}) {
    std::vector<void *> first, second;
    for (int i = 0; i < 400000; ++i) { // past 16 MiB, where the rest will be
      first.push_back(alloc(100));
    }
    for (void *pointer : first) {
      release(pointer);
    }
    std::set<uintptr_t> before = blocks(first);
    if (collect) {
      nalloc_heap_collect(heap);
    } else {
      // Span events in other classes age the empty spans out.
      std::vector<void *> churn;
      for (int i = 0; i < 16 * 300; ++i) {
        churn.push_back(alloc(30000));
      }
      for (void *pointer : churn) {
        release(pointer);
      }
      nalloc_heap_collect(heap); // the churn's own spans
    }
    for (int i = 0; i < 4000; ++i) {
      second.push_back(alloc(400));
    }
    NTEST_CHECK_GT_MSG(overlap(before, blocks(second)),
                       blocks(second).size() / 2, "collect=", collect);
    for (void *pointer : second) {
      release(pointer);
    }
    nalloc_heap_collect(heap);
  }
}

// Buffers that grow through the classes leave each class behind: the spans that
// frees emptied go to the pool when the next class is opened, and the blocks
// come back for it. A batch that fits the row of recycled slots stays there, so
// this one overflows it, and stays under the 8 MiB after which spans of a class
// that needs several go to the huge pages.
NTEST_F(Heap, "Heap.SpansAFreeLeftEmptyGoToTheNextClassOpened") {
  std::set<uintptr_t> before;
  std::vector<void *> first, second;
  for (int i = 0; i < 256; ++i) {
    first.push_back(alloc(20000));
    before.insert(reinterpret_cast<uintptr_t>(first.back()) / BLOCK);
  }
  for (void *pointer : first) {
    release(pointer);
  }
  for (int i = 0; i < 128; ++i) {
    second.push_back(alloc(24000));
  }
  size_t common = 0;
  for (void *pointer : second) {
    common += before.count(reinterpret_cast<uintptr_t>(pointer) / BLOCK);
  }
  NTEST_CHECK_GT(common, second.size() / 2);
  for (void *pointer : second) {
    release(pointer);
  }
}

// A thread that frees a stream of another thread's objects does not hand them
// out: they would come to live in its neighbours' spans, and pin them.
NTEST_F(Heap, "Heap.AStreamOfForeignFreesIsNotHandedOutByTheFreeingThread") {
  std::vector<void *> theirs;
  std::atomic<bool> ready = false, done = false;
  std::thread owner([&] { // alive throughout, so its span stays its own
    for (int i = 0; i < 256; ++i) {
      theirs.push_back(alloc(32));
    }
    ready = true;
    while (!done) {
      std::this_thread::yield();
    }
  });
  std::vector<void *> mine; // its own batch, live, as each side's in a handoff
  for (int i = 0; i < 256; ++i) {
    mine.push_back(alloc(32));
  }
  while (!ready) {
    std::this_thread::yield();
  }
  for (void *pointer : theirs) {
    release(pointer);
  }
  std::set<void *> given(theirs.begin(), theirs.end());
  void *next = alloc(32);
  NTEST_CHECK_EQ(given.count(next), 0U);
  release(next);
  for (void *pointer : mine) {
    release(pointer);
  }
  done = true;
  owner.join();
}

// One foreign object freed among a thread's own is not handed out again by
// that thread: it goes back to its span, away from the neighbours other
// threads may be writing.
NTEST_F(Heap, "Heap.AStrayForeignFreeIsNotReused") {
  std::atomic<void *> stray = nullptr;
  std::atomic<bool> done = false;
  std::thread owner([&] { // alive throughout, so its span stays its own
    stray = alloc(32);
    while (!done) {
      std::this_thread::yield();
    }
  });
  while (stray == nullptr) {
    std::this_thread::yield();
  }
  for (int round = 0; round < 100; ++round) {
    void *own = alloc(32);
    if (round == 50) {
      release(stray);
    }
    void *next = alloc(32);
    NTEST_CHECK_NE_MSG(next, stray, "round=", round);
    release(next);
    release(own);
  }
  done = true;
  owner.join();
}

// A thread that takes over the spans an exited thread left does not take more
// than it needs: another thread starting meanwhile finds spans with room to
// take too, instead of opening its own.
NTEST_F(Heap, "Heap.ASpanLeftByAnExitedThreadIsNotHoardedByTheFirstToAdopt") {
  std::set<uintptr_t> left;
  std::vector<void *> leaked;
  std::thread([&] {
    std::vector<void *> objects;
    for (int i = 0; i < 8192; ++i) {
      objects.push_back(alloc(48));
      left.insert(reinterpret_cast<uintptr_t>(objects.back()) / BLOCK);
    }
    for (size_t i = 0; i < objects.size(); i += 2) {
      release(objects[i]);
    }
    for (size_t i = 1; i < objects.size(); i += 2) {
      leaked.push_back(objects[i]);
    }
  }).join();
  NTEST_REQUIRE_GT(left.size(), 2U);
  std::atomic<bool> first_has = false, done = false;
  std::thread first([&] {
    void *p = alloc(48);
    first_has = true;
    while (!done) {
      std::this_thread::yield();
    }
    release(p);
  });
  while (!first_has) {
    std::this_thread::yield();
  }
  void *p = alloc(48);
  NTEST_CHECK_EQ(left.count(reinterpret_cast<uintptr_t>(p) / BLOCK), 1U);
  release(p);
  done = true;
  first.join();
  for (void *pointer : leaked) {
    release(pointer);
  }
  leaked.clear();
}

// Slots a thread adopted go back to their spans when it exits, so the owner
// gets every one of them back.
NTEST_F(Heap, "Heap.AdoptedSlotsGoHomeWhenTheThreadExits") {
  std::vector<void *> mine;
  for (int i = 0; i < 256; ++i) {
    mine.push_back(alloc(48));
  }
  std::thread([&] {
    for (void *pointer : mine) {
      release(pointer);
    }
  }).join();
  nalloc_heap_collect(heap);
  std::set<void *> given(mine.begin(), mine.end()), again;
  for (int i = 0; i < 256; ++i) {
    again.insert(alloc(48));
  }
  NTEST_CHECK_EQ(again, given);
  for (void *pointer : again) {
    release(pointer);
  }
}

// A thread that collects adopts the abandoned spans of a class it never used,
// and when it exits gives them back once others have freed their objects.
NTEST_F(Heap, "Heap.SpansOfAClassAThreadNeverUsedAreGivenBackAfterCollect") {
  const size_t size = 512, count = 1024; // eight full spans, all adopted
  std::vector<char *> objects(count);
  std::thread([&] {
    for (char *&o : objects) {
      o = static_cast<char *>(alloc(size));
      memset(o, 1, size);
    }
  }).join(); // exits with every object live: its spans are abandoned
  std::thread([&] {
    release(alloc(16)); // registers, in another class
    nalloc_heap_collect(heap);
    std::thread([&] {
      for (char *o : objects) {
        release(o);
      }
    }).join();
  }).join();
  nalloc_heap_retain(heap, 0);
  auto [low, high] = std::minmax_element(objects.begin(), objects.end());
  NTEST_CHECK_EQ(resident(*low, static_cast<size_t>(*high - *low) + size), 0U);
}

// Classes that alternate in phases reuse each other's blocks every round: the
// emptied class lets its spans go, and the pool hands the blocks to the next.
NTEST_F(Heap, "Heap.ClassesThatAlternateReuseEachOthersBlocks") {
  auto round = [&] {
    std::vector<void *> first, second;
    std::set<uintptr_t> blocks;
    for (int i = 0; i < 512; ++i) {
      first.push_back(alloc(20000));
      blocks.insert(reinterpret_cast<uintptr_t>(first.back()) / BLOCK);
    }
    for (void *pointer : first) {
      release(pointer);
    }
    size_t common = 0;
    for (int i = 0; i < 512; ++i) {
      second.push_back(alloc(24000));
      common +=
          blocks.count(reinterpret_cast<uintptr_t>(second.back()) / BLOCK);
    }
    for (void *pointer : second) {
      release(pointer);
    }
    return common;
  };
  for (int i = 0; i < 8; ++i) {
    NTEST_CHECK_GT_MSG(round(), 0U, "i=", i);
  }
}

NTEST_F(Heap, "Heap.RetainGivesFreeBlocksBackAndKeepAllDoesNot") {
  const size_t size = 32 * BLOCK;
  char *run = static_cast<char *>(alloc(size));
  memset(run, 1, size);
  NTEST_REQUIRE_EQ(resident(run, size), size / PAGE);
  release(run);
  nalloc_heap_retain(heap, SIZE_MAX);
  NTEST_CHECK_EQ(resident(run, size), size / PAGE);
  nalloc_heap_retain(heap, 0);
  NTEST_CHECK_EQ(resident(run, size), 0U);
  run = static_cast<char *>(alloc(size));
  NTEST_CHECK_EQ(std::count(run, run + size, 0), static_cast<ptrdiff_t>(size));
  release(run);
}

// A thread that leaves after freeing much of its memory has no later free to
// purge it, so the blocks it gave back do not wait out the delay.
NTEST_F(Heap, "Heap.ABusyThreadsBlocksAreGivenBackWhenItExits") {
  const size_t size = 2048, count = 1000; // some thirty spans
  std::vector<char *> objects(count);
  std::thread([&] {
    for (char *&o : objects) {
      o = static_cast<char *>(alloc(size));
      memset(o, 1, size);
    }
    for (char *o : objects) {
      release(o);
    }
  }).join();
  auto [low, high] = std::minmax_element(objects.begin(), objects.end());
  NTEST_CHECK_EQ(resident(*low, static_cast<size_t>(*high - *low) + size), 0U);
}

// Slots that threads left give their pages back with the next free that gives
// blocks back after the delay, and serve the threads that take them next; the
// slot of a thread still registered keeps its rows.
NTEST_F(Heap, "Heap.SlotsThatThreadsLeftServeTheNextThreads") {
  constexpr int threads = 8;
  void *kept = alloc(100); // on the main thread's row
  release(kept);
  std::atomic<int> wrong = 0;
  for (int generation = 0; generation < 2; ++generation) {
    std::atomic<int> ready = 0;
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i) {
      pool.emplace_back([&] { // a row in every class through 8 KiB
        for (size_t size = 16; size <= 8192;
             size += size < 128 ? 16 : size / 4) {
          void *first = alloc(size);
          release(first);
          void *again = alloc(size);
          wrong += again != first;
          release(again);
        }
        ++ready;
        while (ready < threads) { // all at once, each in a slot of its own
          sleep_ms(1);
        }
      });
    }
    for (std::thread &thread : pool) {
      thread.join();
    }
    sleep_ms(50);
    release(alloc(9 << 20)); // above the run a thread keeps
  }
  NTEST_CHECK_EQ(wrong.load(), 0);
  NTEST_CHECK_EQ(alloc(100), kept);
  release(kept);
}

// Many threads that leave groups in every class through 8 KiB exit at once.
NTEST_F(Heap, "Heap.ManyThreadsGiveBackTheirGroupsAtOnce") {
  constexpr int threads = 32;
  std::atomic<int> ready = 0;
  std::vector<std::thread> pool;
  for (int i = 0; i < threads; ++i) {
    pool.emplace_back([&] {
      for (size_t size = 16; size <= 8192; size += size < 128 ? 16 : size / 4) {
        release(alloc(size));
      }
      ++ready;
      while (ready < threads) {
        sleep_ms(1);
      }
    });
  }
  for (std::thread &thread : pool) {
    thread.join();
  }
  void *p = alloc(100);
  NTEST_CHECK_NE(p, nullptr);
  release(p);
}

// Spans a thread left in use are abandoned, and if the others give the rest
// back and none adopts them, they are released all the same by the next free
// that gives blocks back after the delay.
NTEST_F(Heap, "Heap.AbandonedSpansThatOtherThreadsEmptiedAreReleased") {
  const size_t size = 2048, count = 1000; // some thirty spans
  std::vector<char *> objects(count);
  std::thread([&] {
    for (char *&o : objects) {
      o = static_cast<char *>(alloc(size));
      memset(o, 1, size);
    }
  }).join();
  for (char *o : objects) {
    release(o);
  }
  sleep_ms(50);
  void *run = alloc(9 << 20); // above the run a thread keeps
  release(run);
  auto [low, high] = std::minmax_element(objects.begin(), objects.end());
  // The last slots freed wait to be posted: one span stays.
  NTEST_CHECK_LE(resident(*low, static_cast<size_t>(*high - *low) + size),
                 BLOCK / PAGE);
}

// What another thread gives back reaches the owner, as many slots as there are:
// the slots of twenty spans freed by another thread are handed out again before
// new spans are opened, and so are those of far more spans than the owner's
// queues hold, which are posted the other way.
NTEST_F(Heap, "Heap.SlotsGivenBackByAnotherThreadAreHandedOutAgain") {
  const size_t size = 4000; // a span of sixteen
  for (size_t spans : {size_t(20), size_t(400)}) {
    std::vector<void *> objects(spans * 16);
    for (void *&o : objects) {
      o = alloc(size);
      NTEST_REQUIRE_NE(o, nullptr);
    }
    std::set<void *> first(objects.begin(), objects.end());
    std::thread([&] {
      release(
          alloc(16)); // a thread that allocates gathers and queues its frees
      for (void *o : objects) {
        release(o);
      }
    }).join();
    size_t fresh = 0;
    for (void *&o : objects) {
      o = alloc(size);
      NTEST_REQUIRE_NE(o, nullptr);
      fresh += first.count(o) == 0;
    }
    NTEST_CHECK_LE_MSG(fresh, 2U * 16,
                       "spans=", spans); // the last words wait to be posted
    for (void *o : objects) {
      release(o);
    }
  }
}

// An owner that exits with returns still in its queues applies them first: its
// spans, all emptied by another thread, are released, and the blocks are the
// next ones taken.
NTEST_F(Heap, "Heap.ReturnsStillQueuedWhenTheirOwnerExitsAreApplied") {
  const size_t size = 4000, count = 16 * 20;
  std::vector<void *> objects(count);
  std::atomic<int> stage = 0;
  std::thread owner([&] {
    for (void *&o : objects) {
      o = alloc(size);
      memset(o, 1, size);
    }
    stage = 1;
    while (stage != 2) {
      std::this_thread::yield();
    }
  });
  while (stage != 1) {
    std::this_thread::yield();
  }
  release(alloc(16));
  for (void *o : objects) {
    release(o);
  }
  stage = 2;
  owner.join();
  sleep_ms(50);
  void *run = alloc(9 << 20); // a free of a run above the one kept gives back
  release(run);
  auto [low, high] = std::minmax_element(objects.begin(), objects.end());
  // The last slots freed wait in the freeing thread's cell: one span stays.
  NTEST_CHECK_LE(resident(*low, static_cast<size_t>(static_cast<char *>(*high) -
                                                    static_cast<char *>(*low)) +
                                    size),
                 BLOCK / PAGE);
}

NTEST_F(Heap, "Heap.FreeBlocksAreGivenBackOnceTheyHaveBeenFreeForTheDelay") {
  const size_t size = 9 << 20; // above the run a thread keeps
  nalloc_heap_retain(heap, 50);
  char *old = static_cast<char *>(alloc(size));
  char *young = static_cast<char *>(alloc(size));
  memset(old, 1, size);
  memset(young, 1, size);
  release(old);
  sleep_ms(150);
  release(young); // this free finds `old` past the delay and gives it back
  // On huge pages, all but the one `old` shares with `young`.
  NTEST_CHECK_LE(resident(old, size), size_t(2 << 20) / PAGE);
  NTEST_CHECK_EQ(resident(young, size), size / PAGE);
}

// The portion of a huge page shared with a live run stays until both runs
// are freed. Windows can decommit the whole freed run immediately.
NTEST_F(Heap, "Heap.PurgePreservesTheNeighboringLiveRun") {
  const size_t size = 9 << 20;    // runs past the one kept
  void *filler = alloc(16 << 20); // a heap that used 8 MiB asks for huge pages
  char *first = static_cast<char *>(alloc(size));
  char *second = static_cast<char *>(alloc(size));
  NTEST_REQUIRE_EQ(second, first + size);
  memset(first, 1, size);
  memset(second, 1, size);
  release(first);
  nalloc_heap_retain(heap, 0);
#ifdef _WIN32
  size_t shared = 0;
#else
  size_t shared = (reinterpret_cast<uintptr_t>(second) % (2 << 20)) / PAGE;
#endif
  NTEST_CHECK_EQ(resident(first, size), shared);
  NTEST_CHECK_EQ(resident(second, size), size / PAGE);
  release(second);
  nalloc_heap_retain(heap, 0);
  NTEST_CHECK_EQ(resident(first, 2 * size), 0U);
  release(filler);
}

NTEST_F(Heap, "Heap.CallocOfLargeRunsWritesOnlyBlocksThatWereUsed") {
  auto zeroed = [](const char *run, size_t size) {
    return std::count(run, run + size, 0) == static_cast<ptrdiff_t>(size);
  };
  const size_t size = 16 << 20;
  char *fresh = static_cast<char *>(nalloc_heap_calloc(heap, 1, size));
  NTEST_REQUIRE_NE(fresh, nullptr);
  NTEST_CHECK_EQ(resident(fresh, size), 0U); // nothing was written
  NTEST_CHECK(zeroed(fresh, size));
  release(fresh);
  char *dirty = static_cast<char *>(alloc(size));
  memset(dirty, 0xff, size);
  release(dirty);
  char *again = static_cast<char *>(nalloc_heap_calloc(heap, 1, size));
  NTEST_CHECK(zeroed(again, size)); // the same blocks, written before
  release(again);
  nalloc_heap_retain(heap, 0);
  char *given = static_cast<char *>(nalloc_heap_calloc(heap, 1, size));
  NTEST_CHECK_EQ(resident(given, size), 0U); // given back: zero pages already
  release(given);
  char *kept = static_cast<char *>(alloc(3 * BLOCK + 1)); // a kept run
  memset(kept, 0xff, 3 * BLOCK + 1);
  release(kept);
  kept = static_cast<char *>(nalloc_heap_calloc(heap, 1, 3 * BLOCK + 1));
  NTEST_CHECK(zeroed(kept, 3 * BLOCK + 1));
  release(kept);
}

#ifdef _WIN32
// CTest isolates the job's commit limit in a separate process.
NTEST("SizedHeap.FailedCommitReleasesTheClaim") {
  if (getenv("NALLOC_TEST_COMMIT_LIMIT") == nullptr) {
    NTEST_SKIP("requires the isolated commit-limit test");
  }
  constexpr size_t mib = 1 << 20;
  nalloc_heap *heap = nalloc_heap_create(32 * mib);
  NTEST_REQUIRE_NE(heap, nullptr);
  char *first = static_cast<char *>(nalloc_heap_alloc(heap, mib));
  NTEST_REQUIRE_NE(first, nullptr);
  first[0] = 'a';
  NTEST_REQUIRE(limit_commit(12 * mib));

  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_realloc(heap, first, 32 * mib), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
  NTEST_CHECK_EQ(first[0], 'a');
  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_alloc(heap, 31 * mib), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);

  void *next_run = nalloc_heap_alloc(heap, mib);
  NTEST_CHECK_EQ(next_run, first + mib);
  nalloc_heap_free(heap, next_run);
  nalloc_heap_free(heap, first);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}
#endif

struct Held {
  char *run;
  size_t size;
};

// One run of half a block to twenty blocks, past one bitmap word of the pool
// and past the run a thread keeps, sometimes aligned; every page carries the
// id.
static void take_run(nalloc_heap *heap, uint32_t r, char id,
                     std::vector<Held> *held) {
  size_t size = (1 + r % 40) * BLOCK / 2 + 1 + (r >> 8) % 4096;
  size_t alignment = (r >> 16) % 4 == 0 ? size_t(1) << (12 + (r >> 20) % 8) : 1;
  char *run = static_cast<char *>(nalloc_heap_aligned_alloc(
      heap, alignment < 16 ? 16 : alignment, alignment == 1 ? size : size + 1));
  NTEST_REQUIRE_NE(run, nullptr);
  NTEST_REQUIRE_EQ(reinterpret_cast<uintptr_t>(run) % alignment, 0U);
  for (size_t o = 0; o < size; o += 4096) {
    run[o] = id;
  }
  run[size - 1] = id;
  held->push_back({run, size});
}

// Pages of the run that do not carry the id.
static long foreign_pages(const Held &held, char id) {
  long bad = held.run[held.size - 1] != id;
  for (size_t o = 0; o < held.size; o += 4096) {
    bad += held.run[o] != id;
  }
  return bad;
}

// Threads take and give runs of blocks through the lock-free pool while the
// blocks age past a 1 ms delay and are purged. A run that two threads held at
// once would show a foreign id before it is given back.
NTEST_F(Heap, "Heap.ConcurrentRunsOfBlocksNeverOverlap") {
  nalloc_heap_retain(heap, 1);
  std::atomic<long> bad = 0;
  std::vector<std::thread> workers;
  for (unsigned id = 1; id <= 8; ++id) {
    workers.emplace_back([&, id] {
      uint32_t seed = id * 101;
      std::vector<Held> held;
      for (int step = 0; step < 4000; ++step) {
        uint32_t r = next(&seed);
        if (held.size() < 24 && r % 3 != 0) {
          take_run(heap, r, static_cast<char>(id), &held);
        } else if (!held.empty()) {
          size_t k = r % held.size();
          bad += foreign_pages(held[k], static_cast<char>(id));
          release(held[k].run);
          held[k] = held.back();
          held.pop_back();
        }
        if (step % 500 == 0) {
          sleep_ms(2); // let blocks age past the delay
        }
      }
      for (const Held &h : held) {
        release(h.run);
      }
      nalloc_heap_detach(heap);
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }
  NTEST_CHECK_EQ(bad.load(), 0);
}

// The delay changes while another thread gives runs back to the pool, which
// reads it to decide when to purge; the delay set last holds. The delays are
// long enough that setting them purges nothing.
NTEST_F(Heap, "Heap.TheDelayChangesWhileAnotherThreadGivesBlocksBack") {
  const size_t size = 1 << 20;
  char *last = nullptr;
  std::atomic<bool> done = false;
  std::thread other([&] {
    for (int i = 0; i < 2000; ++i) {
      last = static_cast<char *>(alloc(size));
      NTEST_REQUIRE_NE(last, nullptr);
      memset(last, 1, size);
      release(last);
      nalloc_heap_collect(heap); // gives the kept run to the pool
    }
    nalloc_heap_detach(heap);
    done = true;
  });
  for (size_t i = 0; !done; ++i) {
    nalloc_heap_retain(heap, i % 2 == 0 ? 1000000 : SIZE_MAX);
  }
  other.join();
  nalloc_heap_retain(heap, 0);
  NTEST_CHECK_EQ(resident(last, size), 0U);
}

NTEST_F(Heap, "Heap.HeapsAreIndependent") {
  nalloc_heap *other = nalloc_heap_create(0);
  NTEST_REQUIRE_NE(other, nullptr);
  void *a = alloc(100), *b = nalloc_heap_alloc(other, 100);
  NTEST_CHECK_NE(a, b);
  memset(a, 1, 100);
  memset(b, 2, 100);
  NTEST_CHECK_EQ(nalloc_heap_usable_size(other, b), 112U);
  nalloc_heap_free(other, b);
  NTEST_CHECK_EQ(static_cast<unsigned char *>(a)[99], 1);
  release(a);
  NTEST_CHECK(!(nalloc_heap_destroy(other))); // this thread is registered
  NTEST_CHECK_EQ(errno, EBUSY);
  NTEST_CHECK(nalloc_heap_detach(other));
  NTEST_CHECK(nalloc_heap_destroy(other));
}

NTEST("Destroy.WaitsForThreadsToExitOrDetach") {
  nalloc_heap *heap = nalloc_heap_create(0);
  NTEST_REQUIRE_NE(heap, nullptr);
  std::thread([&] {
    nalloc_heap_free(heap, nalloc_heap_alloc(heap, 100));
  }).join();
  void *pointer = nalloc_heap_alloc(heap, 100); // this thread registers
  errno = 0;
  NTEST_CHECK(!(nalloc_heap_destroy(heap)));
  NTEST_CHECK_EQ(errno, EBUSY);
  nalloc_heap_free(heap, pointer); // the heap stays usable
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// Any count of blocks, odd or even, lays the metadata out aligned: groups take
// spans and other threads' frees post to them in every heap.
NTEST("Create.AnyBlockCountWorks") {
  for (size_t blocks = 17; blocks <= 20; ++blocks) {
    nalloc_heap *heap = nalloc_heap_create(blocks << 16);
    NTEST_REQUIRE_NE(heap, nullptr);
    std::vector<void *> objects;
    for (size_t size = 16; size <= 4096; size *= 2) {
      for (int i = 0; i < 20; ++i) {
        void *pointer = nalloc_heap_alloc(heap, size);
        NTEST_REQUIRE_NE(pointer, nullptr);
        memset(pointer, 1, size);
        objects.push_back(pointer);
      }
    }
    std::thread([&] {
      for (void *pointer : objects) {
        nalloc_heap_free(heap, pointer);
      }
      nalloc_heap_detach(heap);
    }).join();
    nalloc_heap_collect(heap);
    NTEST_CHECK(nalloc_heap_detach(heap));
    NTEST_CHECK(nalloc_heap_destroy(heap));
  }
}

// A small heap serves a big class by runs, so aligned requests of such a class
// do too: they cannot open a span of 16 slots.
NTEST("SizedHeap.AlignedRequestsOfBigClassesSucceedInSmallHeaps") {
  for (size_t mib : {size_t(1), size_t(2), size_t(4)}) {
    nalloc_heap *heap = nalloc_heap_create(mib << 20);
    NTEST_REQUIRE_NE(heap, nullptr);
    for (int round = 0; round < 2; ++round) {
      for (size_t alignment = 32; alignment <= BLOCK; alignment *= 2) {
        for (size_t size :
             {size_t(1000), size_t(5000), size_t(9000), size_t(70000),
              size_t(131072), size_t(300000), MAX_FIXED}) {
          void *pointer = nalloc_heap_aligned_alloc(heap, alignment, size);
          NTEST_REQUIRE_NE_MSG(pointer, nullptr, "heap=", mib, " ",
                               "alignment=", alignment, " ", "size=", size);
          NTEST_CHECK_EQ(reinterpret_cast<uintptr_t>(pointer) % alignment, 0U);
          NTEST_CHECK_GE(nalloc_heap_usable_size(heap, pointer), size);
          nalloc_heap_free(heap, pointer);
        }
      }
    }
    NTEST_CHECK(nalloc_heap_detach(heap));
    NTEST_CHECK(nalloc_heap_destroy(heap));
  }
}

// A run that holds one object of a big class has no neighbour to pad against:
// a class that is a multiple of a block fills its blocks exactly, aligned or
// not.
NTEST("SizedHeap.RunsOfOneObjectTakeTheClassSizeNotTheStride") {
  for (size_t alignment : {size_t(1), size_t(4096)}) {
    for (size_t size : {BLOCK, 2 * BLOCK}) {
      nalloc_heap *heap = nalloc_heap_create(size_t(4) << 20);
      NTEST_REQUIRE_NE(heap, nullptr);
      size_t count = 0, usable = 0;
      while (void *pointer = nalloc_heap_aligned_alloc(heap, alignment, size)) {
        usable = nalloc_heap_usable_size(heap, pointer);
        ++count;
      }
      NTEST_CHECK_EQ_MSG(usable, size, "alignment=", alignment);
      NTEST_CHECK_EQ_MSG(count, (size_t(4) << 20) / size, "size=", size,
                         " alignment=", alignment);
      NTEST_CHECK(nalloc_heap_detach(heap));
      NTEST_CHECK(nalloc_heap_destroy(heap));
    }
  }
}

// An aligned request of a big class that finds the heap full gives back the
// spans the thread holds empty, as any other request does, before it fails.
NTEST("SizedHeap.AlignedBigRequestsReleaseIdleSpansBeforeTheyFail") {
  nalloc_heap *heap = nalloc_heap_create(size_t(1) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  std::vector<void *> live;
  for (void *p; (p = nalloc_heap_alloc(heap, 16)) != nullptr;) {
    live.push_back(p);
  }
  for (void *pointer : live) {
    nalloc_heap_free(heap, pointer);
  }
  void *aligned = nalloc_heap_aligned_alloc(heap, 4096, 1);
  NTEST_CHECK_NE(aligned, nullptr);
  NTEST_CHECK_EQ(reinterpret_cast<uintptr_t>(aligned) % 4096, 0U);
  nalloc_heap_free(heap, aligned);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// Aligned slots freed in spans that are no longer the thread's newest serve
// aligned requests again: a heap filled with them, half freed, takes as many.
NTEST("SizedHeap.AlignedBigSlotsFreedInOlderSpansAreReused") {
  nalloc_heap *heap = nalloc_heap_create(size_t(4) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  std::vector<void *> live;
  for (void *p;
       (p = nalloc_heap_aligned_alloc(heap, 16384, 16384)) != nullptr;) {
    live.push_back(p);
  }
  NTEST_REQUIRE_GT(live.size(), size_t(64));
  std::thread([&] { // remote frees, and local ones past the row
    for (size_t i = 0; i < live.size(); i += 4) {
      nalloc_heap_free(heap, live[i]);
    }
  })
      .join();
  for (size_t i = 2; i < live.size(); i += 4) {
    nalloc_heap_free(heap, live[i]);
  }
  for (size_t i = 0; i < live.size(); i += 2) {
    live[i] = nalloc_heap_aligned_alloc(heap, 16384, 16384);
    NTEST_REQUIRE_NE_MSG(live[i], nullptr, "i=", i);
  }
  for (void *pointer : live) {
    nalloc_heap_free(heap, pointer);
  }
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// Threads that exit holding an aligned object of a big class leave the free
// slots of their spans to the next thread that makes such a request: each must
// not take spans of its own until the heap is full of one object each.
NTEST("SizedHeap.AlignedBigSlotsOfExitedThreadsAreReused") {
  nalloc_heap *heap = nalloc_heap_create(size_t(4) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  std::vector<void *> left(128, nullptr);
  for (void *&pointer : left) {
    std::thread([&] {
      pointer = nalloc_heap_aligned_alloc(heap, 16384, 16);
    }).join();
    NTEST_REQUIRE_NE_MSG(pointer, nullptr, "thread=", &pointer - &left[0]);
  }
  nalloc_heap_collect(heap); // this thread adopts them all
  for (int i = 0; i < 64; ++i) {
    void *pointer = nalloc_heap_aligned_alloc(heap, 16384, 16);
    NTEST_REQUIRE_NE_MSG(pointer, nullptr, "i=", i);
    left.push_back(pointer);
  }
  for (void *pointer : left) {
    nalloc_heap_free(heap, pointer);
  }
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// The process has a limited number of thread-specific keys, one per heap.
NTEST("Create.FailsCleanlyWhenNoThreadKeyIsLeft") {
  std::vector<nalloc_heap *> heaps;
  std::vector<void *> objects;
  errno = 0;
  for (int i = 0; i < 8192; ++i) { // Windows has some 4000 keys
    nalloc_heap *heap = nalloc_heap_create(size_t(1) << 20);
    if (heap == nullptr) {
      break;
    }
    heaps.push_back(heap);
  }
  NTEST_CHECK_EQ(errno, EAGAIN);
  NTEST_CHECK_LT(heaps.size(), size_t(8192));
  for (size_t i = 0; i < heaps.size(); ++i) {
    void *pointer = nalloc_heap_alloc(heaps[i], 100);
    if (pointer == nullptr) {
      NTEST_CHECK_NE_MSG(pointer, nullptr, "i=", i, " errno=", errno);
      break;
    }
    NTEST_CHECK_NE(nalloc_heap_usable_size(heaps[i], pointer), size_t(0));
    memset(pointer, static_cast<int>(i % 251 + 1), 100);
    objects.push_back(pointer);
  }
  for (size_t i = 0; i < objects.size(); ++i) {
    const unsigned char *bytes = static_cast<unsigned char *>(objects[i]);
    for (size_t k = 0; k < 100; ++k) {
      NTEST_CHECK_EQ_MSG(bytes[k], i % 251 + 1, "i=", i);
    }
    nalloc_heap_free(heaps[i], objects[i]);
    NTEST_CHECK(nalloc_heap_detach(heaps[i]));
  }
  for (nalloc_heap *heap : heaps) {
    NTEST_CHECK(nalloc_heap_destroy(heap));
  }
  nalloc_heap *again = nalloc_heap_create(size_t(1) << 20);
  NTEST_REQUIRE_NE(again, nullptr);
  NTEST_CHECK(nalloc_heap_destroy(again));
}

// A sized heap never hands out more than its size: every class still works,
// classes whose spans would crowd a small heap take runs, alignment is bounded
// by the size, and memory the thread holds idle is given back before a request
// fails.
NTEST("SizedHeap.HoldsNoMoreThanItsSize") {
  for (size_t size : {size_t(1), size_t(1) << 19, size_t(1) << 48}) {
    errno = 0;
    nalloc_heap *heap = nalloc_heap_create(size);
    NTEST_CHECK_EQ_MSG(heap, nullptr, "size=", size);
    NTEST_CHECK_EQ_MSG(errno, EINVAL, "size=", size);
  }
  const size_t size = size_t(4) << 20;
  nalloc_heap *heap = nalloc_heap_create(size);
  NTEST_REQUIRE_NE(heap, nullptr);
  void *aligned = nalloc_heap_aligned_alloc(heap, size / 2, 1);
  NTEST_REQUIRE_NE(aligned, nullptr);
  NTEST_CHECK_EQ(reinterpret_cast<uintptr_t>(aligned) % (size / 2), 0U);
  nalloc_heap_free(heap, aligned);
  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_aligned_alloc(heap, size * 2, 1), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
  std::vector<void *> live;
  for (size_t request = 16; request <= MAX_FIXED; request *= 2) {
    live.push_back(nalloc_heap_alloc(heap, request));
    NTEST_REQUIRE_NE_MSG(live.back(), nullptr, "request=", request);
  }
  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_alloc(heap, size), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
  for (void *pointer : live) {
    nalloc_heap_free(heap, pointer);
  }
  live.clear();
  size_t held = 0;
  for (void *p; (p = nalloc_heap_alloc(heap, 1000)) != nullptr;) {
    live.push_back(p);
    held += 1000;
  }
  NTEST_CHECK_EQ(errno, ENOMEM);
  NTEST_CHECK_GT(held, size / 10 * 9); // all but spans' last slots
  NTEST_CHECK_LT(held, size);
  for (void *pointer : live) {
    nalloc_heap_free(heap, pointer);
  }
  void *again = nalloc_heap_alloc(heap, MAX_FIXED);
  NTEST_CHECK_NE(again, nullptr); // the emptied spans serve other sizes
  nalloc_heap_free(heap, again);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// Small spans stay on small pages; once the heap has used 8 MiB, large runs
// go where it asks for huge pages, past its first 64 MiB here. A small heap
// has no huge part.
NTEST("SizedHeap.LargeRunsGoOnHugePagesSmallSpansDoNot") {
#ifndef __linux__
  NTEST_SKIP("only Linux takes huge-page advice");
#else
  nalloc_heap *heap = nalloc_heap_create(size_t(256) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  void *small = nalloc_heap_alloc(heap, 16);
  auto *early = static_cast<char *>(nalloc_heap_alloc(heap, size_t(16) << 20));
  auto *run = static_cast<char *>(nalloc_heap_alloc(heap, size_t(8) << 20));
  NTEST_REQUIRE_NE(small, nullptr);
  NTEST_REQUIRE_NE(early, nullptr);
  NTEST_REQUIRE_NE(run, nullptr);
  NTEST_CHECK_NE(page_flags(small).find(" nh"), std::string::npos);
  NTEST_CHECK_NE(page_flags(early).find(" nh"), std::string::npos);
  NTEST_CHECK_NE(page_flags(run).find(" hg"), std::string::npos);
  nalloc_heap_free(heap, run);
  nalloc_heap_free(heap, early);
  nalloc_heap_free(heap, small);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
  heap = nalloc_heap_create(size_t(16) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  run = static_cast<char *>(nalloc_heap_alloc(heap, size_t(8) << 20));
  NTEST_REQUIRE_NE(run, nullptr);
  NTEST_CHECK_NE(page_flags(run).find(" nh"), std::string::npos);
  nalloc_heap_free(heap, run);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
#endif
}

// A class that fills its first span goes on huge pages, unless one span is half
// a huge page or more: its slots are freed one by one, and a huge page would
// keep them all resident while any is in use.
NTEST("SizedHeap.SpansOfBigSlotsStayOnSmallPages") {
#ifndef __linux__
  NTEST_SKIP("only Linux takes huge-page advice");
#else
  nalloc_heap *heap = nalloc_heap_create(size_t(256) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  void *early =
      nalloc_heap_alloc(heap, size_t(16) << 20); // the heap is dense now
  NTEST_REQUIRE_NE(early, nullptr);
  std::vector<void *> slots, bigger;
  for (int i = 0; i < 40;
       ++i) { // 4 KiB slots: a span holds 16 of a block's worth
    slots.push_back(nalloc_heap_alloc(heap, 4096));
    NTEST_REQUIRE_NE(slots.back(), nullptr);
  }
  for (int i = 0; i < 40; ++i) { // 300 KB slots: a span is 16 of them, 5 MiB
    bigger.push_back(nalloc_heap_alloc(heap, 300000));
    NTEST_REQUIRE_NE(bigger.back(), nullptr);
  }
  NTEST_CHECK_NE(page_flags(slots.back()).find(" hg"), std::string::npos);
  for (void *pointer : bigger) {
    NTEST_CHECK_NE(page_flags(pointer).find(" nh"), std::string::npos);
  }
  for (void *pointer : slots) {
    nalloc_heap_free(heap, pointer);
  }
  for (void *pointer : bigger) {
    nalloc_heap_free(heap, pointer);
  }
  nalloc_heap_free(heap, early);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
#endif
}

NTEST("SizedHeap.RunsLargerThanATebibyteFailInALargerHeap") {
  const size_t tebibyte = size_t(1) << 40;
  nalloc_heap *heap = commit_available() < tebibyte + tebibyte / 32
                          ? nullptr
                          : nalloc_heap_create(2 * tebibyte);
  if (heap == nullptr) {
    NTEST_SKIP("no room for a 2 TiB reservation or a TiB of memory");
  }
  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_alloc(heap, tebibyte), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
  void *pointer = nalloc_heap_alloc(heap, tebibyte - BLOCK);
  NTEST_REQUIRE_NE(pointer, nullptr);
  NTEST_CHECK_EQ(nalloc_heap_usable_size(heap, pointer), tebibyte - BLOCK);
  NTEST_CHECK_EQ(nalloc_heap_realloc(heap, pointer, tebibyte), nullptr);
  NTEST_CHECK_EQ(nalloc_heap_usable_size(heap, pointer), tebibyte - BLOCK);
  nalloc_heap_free(heap, pointer);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

NTEST_F(Heap, "Heap.DetachedThreadRegistersAgain") {
  void *first = alloc(100);
  release(first);
  NTEST_REQUIRE(nalloc_heap_detach(heap));
  void *second = alloc(100);
  NTEST_REQUIRE_NE(second, nullptr);
  release(second);
  NTEST_REQUIRE(nalloc_heap_detach(heap));
  NTEST_REQUIRE(nalloc_heap_detach(heap)); // and again is harmless
}

// The size bytes at pointer all hold byte.
static bool holds(const void *pointer, size_t size, unsigned char byte) {
  const auto *bytes = static_cast<const unsigned char *>(pointer);
  return size == 0 ||
         (bytes[0] == byte && memcmp(bytes, bytes + 1, size - 1) == 0);
}

// An object of one round of a heap's use, chosen by r, of size bytes: in big
// classes' aligned slots and in runs aligned past a block, in a large run,
// grown by realloc through classes into a run, or zeroed by calloc in a class
// or a run, which must read zero.
static void *round_object(nalloc_heap *heap, uint32_t r, size_t &size) {
  size = r % 4 < 2 ? 1 + r % 1000 : 1000 + r % 40000;
  void *pointer = nullptr;
  if (r % 8 == 4) {
    size_t align = r % 16 == 4 ? 4 * BLOCK : size_t(128) << (r >> 4) % 6;
    pointer = nalloc_heap_aligned_alloc(heap, align, size);
    NTEST_CHECK_EQ(reinterpret_cast<uintptr_t>(pointer) % align, 0U);
  } else if (r % 8 == 5) {
    size = MAX_FIXED + 1 + r % BLOCK;
    pointer = nalloc_heap_alloc(heap, size);
  } else if (r % 8 == 6) {
    pointer = nalloc_heap_alloc(heap, 100);
    size = r % 3 == 0 ? MAX_FIXED + 1 : size;
    for (size_t grown : {size_t(3000), size / 2, size}) {
      if (pointer != nullptr) {
        memset(pointer, 9, 100);
        pointer = nalloc_heap_realloc(heap, pointer, grown);
        NTEST_CHECK(pointer == nullptr || holds(pointer, 100, 9));
      }
    }
  } else if (r % 8 == 7) {
    size =
        8 * (r % 4 == 0 ? MAX_FIXED / 8 + 1 + r % (BLOCK / 8) : 1 + r % 2500);
    pointer = nalloc_heap_calloc(heap, size / 8, 8);
    NTEST_CHECK_MSG(pointer == nullptr || holds(pointer, size, 0), "calloc of ",
                    size);
  } else {
    pointer = nalloc_heap_alloc(heap, size);
  }
  return pointer;
}

// One round of a heap's use, every fifth object freed again. Each object holds
// its own byte, checked at the end. False if an allocation failed.
static bool fill_round(nalloc_heap *heap, uint32_t seed, size_t count) {
  struct Object {
    unsigned char *pointer;
    size_t size;
    unsigned char byte;
  };
  std::vector<Object> live;
  for (size_t i = 0; i < count; ++i) {
    size_t size = 0;
    void *pointer = round_object(heap, next(&seed), size);
    if (pointer == nullptr) {
      break;
    }
    NTEST_CHECK_GE(nalloc_heap_usable_size(heap, pointer), size);
    auto byte = static_cast<unsigned char>((i * 31 + seed) | 1);
    memset(pointer, byte, size);
    live.push_back({static_cast<unsigned char *>(pointer), size, byte});
    if (i % 5 == 4) {
      nalloc_heap_free(heap, live[i / 2].pointer);
      live[i / 2].size = 0;
    }
  }
  for (const Object &object : live) {
    NTEST_CHECK(holds(object.pointer, object.size, object.byte));
  }
  return live.size() == count;
}

NTEST("Reset.FillAndResetRoundsReuseTheHeap") {
  nalloc_heap *heap = nalloc_heap_create(0);
  NTEST_REQUIRE_NE(heap, nullptr);
  for (uint32_t round = 0; round < 50; ++round) {
    NTEST_REQUIRE_MSG(fill_round(heap, round, 200), "round=", round);
    NTEST_REQUIRE(nalloc_heap_reset(heap));
    if (round % 10 == 5) { // a reset heap collects like a fresh one
      nalloc_heap_collect(heap);
    }
  }
  NTEST_REQUIRE(nalloc_heap_detach(heap));
  NTEST_REQUIRE(nalloc_heap_destroy(heap));
}

// The smallest heap that holds one round holds every round after a reset: the
// reset frees all of it.
NTEST("Reset.AHeapThatHoldsOneRoundHoldsEveryRound") {
  auto fits = [](size_t size) {
    nalloc_heap *heap = nalloc_heap_create(size);
    NTEST_CHECK_NE(heap, nullptr);
    bool all = fill_round(heap, 1, 100);
    NTEST_CHECK(nalloc_heap_detach(heap) && nalloc_heap_destroy(heap));
    return all;
  };
  const size_t step = size_t(4) << 20;
  size_t size = size_t(1) << 20;
  while (!fits(size + step)) {
    size += step;
    NTEST_REQUIRE_LT(size, size_t(256) << 20);
  }
  while (!fits(size)) { // where one round just fits
    size += BLOCK;
  }
  nalloc_heap *heap = nalloc_heap_create(size);
  NTEST_REQUIRE_NE(heap, nullptr);
  for (int round = 0; round < 200; ++round) {
    NTEST_REQUIRE_MSG(fill_round(heap, 1, 100), "round=", round);
    NTEST_REQUIRE(nalloc_heap_reset(heap));
  }
  NTEST_REQUIRE(nalloc_heap_detach(heap));
  NTEST_REQUIRE(nalloc_heap_destroy(heap));
}

NTEST("Reset.RefusesWhileAnotherThreadIsRegistered") {
  nalloc_heap *heap = nalloc_heap_create(0);
  NTEST_REQUIRE_NE(heap, nullptr);
  auto *mine = static_cast<unsigned char *>(nalloc_heap_alloc(heap, 100));
  memset(mine, 1, 100);
  unsigned char *theirs = nullptr;
  std::atomic<int> step = 0;
  std::thread other([&] {
    theirs = static_cast<unsigned char *>(nalloc_heap_alloc(heap, 5000));
    memset(theirs, 2, 5000);
    step = 1;
    while (step != 2) {
      sleep_ms(1);
    }
    nalloc_heap_free(heap, theirs);
    nalloc_heap_detach(heap);
  });
  while (step != 1) {
    sleep_ms(1);
  }
  errno = 0;
  NTEST_CHECK(!nalloc_heap_reset(heap));
  NTEST_CHECK_EQ(errno, EBUSY);
  NTEST_CHECK(nalloc_heap_detach(heap)); // and with the caller not registered
  errno = 0;
  NTEST_CHECK(!nalloc_heap_reset(heap));
  NTEST_CHECK_EQ(errno, EBUSY);
  // Nothing was freed: both objects keep their bytes, and new ones go
  // elsewhere.
  void *more = nalloc_heap_alloc(heap, 100);
  NTEST_CHECK_NE(more, static_cast<void *>(mine));
  memset(more, 3, 100);
  NTEST_CHECK(holds(mine, 100, 1));
  NTEST_CHECK(holds(theirs, 5000, 2));
  nalloc_heap_free(heap, mine);
  nalloc_heap_free(heap, more);
  step = 2;
  other.join();
  NTEST_CHECK(nalloc_heap_reset(heap));
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

NTEST("Reset.RefusesTheProcessHeap") {
  void *pointer = nalloc_heap_alloc(nullptr, 100);
  NTEST_REQUIRE_NE(pointer, nullptr);
  memset(pointer, 4, 100);
  errno = 0;
  NTEST_CHECK(!nalloc_heap_reset(nullptr));
  NTEST_CHECK_EQ(errno, EINVAL);
  NTEST_CHECK(holds(pointer, 100, 4));
  nalloc_heap_free(nullptr, pointer);
}

// Partly full spans of a class and big slots, then runs until the heap is
// full; how many runs fit, or 0 if the spans did not.
static size_t fill_up(nalloc_heap *heap) {
  for (int i = 0; i < 1020; ++i) {
    if (nalloc_heap_alloc(heap, i < 1000 ? 48 : 3000) == nullptr) {
      return 0;
    }
  }
  size_t runs = 0;
  while (nalloc_heap_alloc(heap, 2 * BLOCK) != nullptr) {
    ++runs;
  }
  return runs;
}

// A heap whose threads have all left is reset by a thread that never
// registered: the spans they abandoned and their runs are free again.
NTEST("Reset.WorksWithNoThreadRegistered") {
  nalloc_heap *heap = nalloc_heap_create(size_t(8) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  size_t first = 0, second = 0;
  std::thread([&] { first = fill_up(heap); }).join();
  NTEST_CHECK(nalloc_heap_reset(heap));
  std::thread([&] { second = fill_up(heap); }).join();
  NTEST_CHECK_GT(first, 0U);
  NTEST_CHECK_EQ(second, first);
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// A thread fills the heap and detaches; the caller, registered all along,
// resets it and fills it again.
NTEST("Reset.FreesTheSpansOfThreadsThatDetached") {
  nalloc_heap *heap = nalloc_heap_create(size_t(8) << 20);
  NTEST_REQUIRE_NE(heap, nullptr);
  NTEST_REQUIRE_NE(nalloc_heap_alloc(heap, 100), nullptr);
  size_t first = 0;
  std::thread([&] {
    first = fill_up(heap);
    NTEST_CHECK(nalloc_heap_detach(heap));
  }).join();
  NTEST_CHECK(nalloc_heap_reset(heap));
  NTEST_CHECK_GT(first, 0U);
  NTEST_CHECK_GE(fill_up(heap), first);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// Frees that other threads made into the caller's span and an abandoned one,
// and that nobody took in, must not reach the spans opened there after the
// reset: the caller would hand out slots in use, and returns to a new span
// would never be seen.
NTEST("Reset.DropsFreesNobodyTookIn") {
  nalloc_heap *heap = nalloc_heap_create(0);
  NTEST_REQUIRE_NE(heap, nullptr);
  std::vector<void *> mine(64), theirs(64), more(64);
  auto fill = [heap](std::vector<void *> &objects) {
    for (void *&pointer : objects) {
      pointer = nalloc_heap_alloc(heap, 16);
      NTEST_CHECK_NE(pointer, nullptr);
    }
  };
  auto abandon = [&] { // a span of the class that nobody owns
    std::thread([&] {
      fill(theirs);
      nalloc_heap_detach(heap);
    }).join();
  };
  fill(mine);
  abandon();
  std::thread([&] { // registered: its frees are queued to this thread
    nalloc_heap_free(heap, nalloc_heap_alloc(heap, 5000));
    std::for_each(mine.begin() + 1, mine.end(),
                  [heap](void *pointer) { nalloc_heap_free(heap, pointer); });
    nalloc_heap_detach(heap);
  })
      .join();
  std::thread([&] { // not registered: its frees go to the abandoned span
    std::for_each(theirs.begin() + 1, theirs.end(),
                  [heap](void *pointer) { nalloc_heap_free(heap, pointer); });
  })
      .join();
  NTEST_REQUIRE(nalloc_heap_reset(heap));
  fill(mine);
  fill(more);
  std::set<void *> distinct(mine.begin(), mine.end());
  distinct.insert(more.begin(), more.end());
  NTEST_CHECK_EQ(distinct.size(), mine.size() + more.size());
  abandon();
  std::thread([&] {
    for (void *pointer : theirs) {
      nalloc_heap_free(heap, pointer);
    }
  }).join();
  nalloc_heap_collect(heap); // adopts the span, empty, and lets it go
  NTEST_CHECK_EQ(nalloc_heap_alloc(heap, MAX_FIXED + 1), theirs[0]);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// The caller stays registered after a reset: destroy waits for it to detach.
NTEST("Reset.ThenDetachAndDestroy") {
  nalloc_heap *heap = nalloc_heap_create(0);
  NTEST_REQUIRE_NE(heap, nullptr);
  NTEST_REQUIRE_NE(nalloc_heap_alloc(heap, 100), nullptr);
  NTEST_REQUIRE_NE(nalloc_heap_alloc(heap, 4 * MAX_FIXED), nullptr);
  NTEST_CHECK(nalloc_heap_reset(heap));
  errno = 0;
  NTEST_CHECK(!nalloc_heap_destroy(heap));
  NTEST_CHECK_EQ(errno, EBUSY);
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// What a reset frees stays resident for the retain delay, for the next round,
// and reads zero through calloc; with no delay it goes back at once.
NTEST("Reset.FreedMemoryFollowsTheRetainDelay") {
  const size_t bytes = 4 * BLOCK;
  nalloc_heap *heap = nalloc_heap_create(0);
  NTEST_REQUIRE_NE(heap, nullptr);
  void *run = nalloc_heap_alloc(heap, bytes);
  NTEST_REQUIRE_NE(run, nullptr);
  memset(run, 5, bytes);
  NTEST_CHECK(nalloc_heap_reset(heap));
  NTEST_CHECK_EQ(resident(run, bytes), bytes / PAGE);
  void *zeroed = nalloc_heap_calloc(heap, 1, bytes);
  NTEST_REQUIRE_NE(zeroed, nullptr);
  NTEST_CHECK(holds(zeroed, bytes, 0));
  nalloc_heap_retain(heap, 0);
  memset(zeroed, 6, bytes);
  NTEST_CHECK(nalloc_heap_reset(heap));
  NTEST_CHECK_EQ(resident(zeroed, bytes), 0U);
  NTEST_CHECK(fill_round(heap, 7, 200));
  NTEST_CHECK(nalloc_heap_reset(heap));
  NTEST_CHECK(nalloc_heap_detach(heap));
  NTEST_CHECK(nalloc_heap_destroy(heap));
}

// Threads hand blocks to each other through shared slots and free what they
// displace: every free but the first few is remote, and every block is checked.
NTEST_F(Heap, "Heap.ThreadsExchangingBlocksNeverCorruptEachOther") {
  constexpr unsigned threads = 6, slots = 1024;
  static std::atomic<unsigned char *> shared[slots];
  for (auto &slot : shared) {
    slot = nullptr;
  }
  std::atomic<long> bad = 0;
  std::vector<std::thread> workers;
  for (unsigned id = 1; id <= threads; ++id) {
    workers.emplace_back([&, id] {
      uint32_t seed = id * 77;
      for (int step = 0; step < 60000; ++step) {
        uint32_t r = next(&seed);
        size_t size = r % 5 == 0 ? 1 + r % 70000 : 1 + r % 600;
        unsigned char *pointer = static_cast<unsigned char *>(alloc(size));
        NTEST_REQUIRE_NE(pointer, nullptr);
        memset(pointer, static_cast<int>(id), std::min<size_t>(size, 64));
        pointer[size - 1] = static_cast<unsigned char>(id);
        unsigned char *old = shared[next(&seed) % slots].exchange(pointer);
        if (old != nullptr) {
          bad += old[0] < 1 || old[0] > threads;
          release(old);
        }
      }
      nalloc_heap_detach(heap);
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }
  for (auto &slot : shared) {
    release(slot.load());
  }
  NTEST_CHECK_EQ(bad.load(), 0);
}

// CTest sets NALLOC_HEAP_SIZE to 1 MiB using either suffix.
NTEST("ProcessHeap.SizeComesFromTheEnvironment") {
  const char *size = getenv("NALLOC_HEAP_SIZE");
  if (size == nullptr ||
      (strcmp(size, "1M") != 0 && strcmp(size, "1024K") != 0)) {
    NTEST_SKIP("needs NALLOC_HEAP_SIZE=1M or 1024K");
  }
  errno = 0;
  NTEST_CHECK_EQ(nalloc_heap_alloc(nullptr, (size_t(1) << 20) + 1), nullptr);
  NTEST_CHECK_EQ(errno, ENOMEM);
  // The whole budget is there: recycled slots live outside the heap.
  void *whole = nalloc_heap_alloc(nullptr, size_t(1) << 20);
  NTEST_CHECK_NE(whole, nullptr);
  nalloc_heap_free(nullptr, whole);
  void *pointer = nalloc_heap_alloc(nullptr, MAX_FIXED);
  NTEST_CHECK_NE(pointer, nullptr);
  nalloc_heap_free(nullptr, pointer);
}

NTEST("ProcessHeap.NullSelectsTheProcessHeapWhichSurvivesFork") {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  void *pointer = nalloc_heap_alloc(nullptr, 100);
  NTEST_REQUIRE_NE(pointer, nullptr);
  NTEST_CHECK_EQ(nalloc_heap_usable_size(nullptr, pointer), 112U);
  nalloc_heap_free(nullptr, pointer);
  std::atomic<bool> stop = false;
  std::thread noise([&] {
    while (!stop) {
      void *p = nalloc_heap_alloc(nullptr, 1000);
      nalloc_heap_free(nullptr, p);
      void *q = nalloc_heap_alloc(nullptr, 3 * MAX_FIXED);
      nalloc_heap_free(nullptr, q);
    }
  });
  for (int i = 0; i < 50; ++i) {
    NTEST_REQUIRE_EQ(in_child([] {
                       for (int k = 0; k < 2000; ++k) {
                         void *p = nalloc_heap_alloc(
                             nullptr, 1 + static_cast<size_t>(k) * 7 % 200000);
                         if (p == nullptr) {
                           return 1;
                         }
                         nalloc_heap_free(nullptr, p);
                       }
                       return 0;
                     }),
                     0);
  }
  stop = true;
  noise.join();
}

// The child's part: free the objects of 4000 bytes a lost thread left, then
// allocate and free as many ten times; 0 if resident memory grew by less than
// 30000 KiB, 1 if not, 2 if it cannot be read.
static int reuse_in_child(void *const *objects, int count) {
  // A child's resident memory need not count the pages it shares with the
  // parent until it touches them (macOS): read them first.
  int sum = 0;
  for (int i = 0; i < count; ++i) {
    sum += static_cast<volatile unsigned char *>(objects[i])[0] +
           static_cast<volatile unsigned char *>(objects[i])[3999];
  }
  long before = process_kib(false);
  if (before < 0 || sum != 2 * count) {
    return 2; // a check that reads nothing must not pass
  }
  for (int i = 0; i < count; ++i) {
    nalloc_heap_free(nullptr, objects[i]);
  }
  std::vector<void *> again(static_cast<size_t>(count));
  for (int round = 0; round < 10; ++round) {
    for (void *&pointer : again) {
      pointer = nalloc_heap_alloc(nullptr, 4000);
      memset(pointer, 2, 4000);
    }
    for (void *pointer : again) {
      nalloc_heap_free(nullptr, pointer);
    }
  }
  long after = process_kib(false);
  int status = after < 0 ? 2 : after - before < 30000 ? 0 : 1;
  if (status != 0) {
    fprintf(stderr, "resident KiB: before=%ld after=%ld\n", before, after);
  }
  return status;
}

// Only the forking thread exists in the child. Objects of another thread are
// freed there, and its spans are adopted, emptied and reused: resident memory
// stays near what the child already had instead of doubling.
NTEST("ProcessHeap.ChildAdoptsTheSpansOfThreadsThatDoNotSurviveFork") {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  constexpr int count = 20000;
  static void *objects[count];
  std::atomic<bool> ready = false, done = false;
  std::thread other([&] {
    for (void *&pointer : objects) {
      pointer = nalloc_heap_alloc(nullptr, 4000);
      memset(pointer, 1, 4000);
    }
    ready = true;
    while (!done) {
      sleep_ms(1);
    }
  });
  while (!ready) {
    sleep_ms(1);
  }
  NTEST_CHECK_EQ(in_child([] { return reuse_in_child(objects, count); }), 0);
  done = true;
  other.join();
  for (void *pointer : objects) {
    nalloc_heap_free(nullptr, pointer);
  }
}

// One thread of steady traffic through spans and large runs.
static void churn(const std::atomic<bool> *stop, uint32_t seed) {
  std::vector<void *> held;
  while (!*stop) {
    uint32_t r = next(&seed);
    size_t size = r % 8 == 0 ? BLOCK * (1 + r % 20) : 1 + r % 5000;
    held.push_back(nalloc_heap_alloc(nullptr, size));
    if (held.size() > 64) {
      size_t k = r % held.size();
      nalloc_heap_free(nullptr, held[k]);
      held[k] = held.back();
      held.pop_back();
    }
  }
  for (void *pointer : held) {
    nalloc_heap_free(nullptr, pointer);
  }
}

// The child's work: allocate, fill, check and free spans and runs.
static int child_work() {
  uint32_t seed = 5;
  for (int k = 0; k < 400; ++k) {
    uint32_t r = next(&seed);
    size_t size = r % 4 == 0 ? BLOCK * (1 + r % 8) : 1 + r % 3000;
    unsigned char *p =
        static_cast<unsigned char *>(nalloc_heap_alloc(nullptr, size));
    if (p == nullptr) {
      return 1;
    }
    memset(p, k, size);
    int wrong = p[size - 1] != static_cast<unsigned char>(k);
    nalloc_heap_free(nullptr, p);
    if (wrong) {
      return 2;
    }
  }
  return 0;
}

// Forks taken while other threads churn must leave a child that works.
// Spans abandoned by a thread that exited before the fork are on the list for
// adoption already; the child must not add them a second time, which would
// make the list a cycle and its first adoption spin forever.
// Every class's recycled slots read as empty before a thread registers and
// after it detaches, whatever the thread's first call is.
NTEST("ProcessHeap.EveryClassWorksBeforeRegisteringAndAfterDetaching") {
  void *foreign = nalloc_heap_alloc(nullptr, 100);
  std::thread([foreign] {
    nalloc_heap_free(nullptr, foreign);
    for (int pass = 0; pass < 2; ++pass) {
      for (size_t size = 16; size <= MAX_FIXED; size += size / 4) {
        void *pointer = nalloc_heap_alloc(nullptr, size);
        NTEST_REQUIRE_NE_MSG(pointer, nullptr, "size=", size);
        memset(pointer, 1, size);
        nalloc_heap_free(nullptr, pointer);
      }
      NTEST_CHECK(nalloc_heap_detach(nullptr));
    }
  }).join();
}

NTEST("ProcessHeap.ChildAdoptsSpansAbandonedBeforeTheFork") {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  void *kept = nullptr;
  std::thread([&] { kept = nalloc_heap_alloc(nullptr, 100); }).join();
  NTEST_CHECK_EQ(in_child(
                     [kept] {
                       void *pointer = nalloc_heap_alloc(nullptr, 100);
                       return pointer != nullptr && pointer != kept ? 0 : 1;
                     },
                     10),
                 0);
  nalloc_heap_free(nullptr, kept);
}

NTEST("ProcessHeap.ForkWhileThreadsChurnLeavesAWorkingChild") {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  std::atomic<bool> stop = false;
  std::vector<std::thread> churners;
  for (unsigned id = 1; id <= 4; ++id) {
    churners.emplace_back(churn, &stop, id * 977);
  }
  for (int i = 0; i < 30; ++i) {
    sleep_ms(2);
    NTEST_REQUIRE_EQ(in_child(child_work), 0);
  }
  stop = true;
  for (auto &churner : churners) {
    churner.join();
  }
}

// More than a thread keeps, so that its free gives it back.
static constexpr size_t LONG_RUN = 16 * MAX_FIXED + BLOCK;

// The child's part: zeroed runs and slots of 32 KiB, all filled, so that memory
// that is dirty or handed out twice shows. 0 if none is.
static int fill_in_child() {
  std::vector<std::pair<unsigned char *, size_t>> held;
  auto filled = [](const unsigned char *p, size_t size, size_t value) {
    return p[0] == value && memcmp(p, p + 1, size - 1) == 0;
  };
  for (int k = 0; k < 36; ++k) {
    size_t size = k < 4 ? LONG_RUN : 32768;
    auto *p = static_cast<unsigned char *>(
        k < 4 ? nalloc_heap_calloc(nullptr, 1, size)
              : nalloc_heap_alloc(nullptr, size));
    if (p == nullptr) {
      return 1;
    }
    if (k < 4 && !filled(p, size, 0)) {
      return 2;
    }
    held.emplace_back(p, size);
    memset(p, static_cast<int>(held.size()), size);
  }
  for (size_t k = 0; k < held.size(); ++k) {
    if (!filled(held[k].first, held[k].second, k + 1)) {
      return 3;
    }
    nalloc_heap_free(nullptr, held[k].first);
  }
  return 0;
}

// Fork while another thread is held as it gives back blocks that were clean
// until it filled them: those of the last count of its objects of size bytes.
static void fork_during_release(size_t size, size_t count) {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  nalloc_heap_retain(nullptr, 0); // what earlier tests used is clean again
  nalloc_heap_retain(nullptr, 20);
  // The first run takes the heap past its first blocks: long runs, and spans of
  // a class that has one, now come from the same part.
  void *first = nalloc_heap_alloc(nullptr, LONG_RUN);
  std::atomic<bool> held = false, done = false;
  std::thread other([&] {
    std::vector<void *> objects;
    for (size_t k = 0; k < 2 * count; ++k) {
      objects.push_back(nalloc_heap_alloc(nullptr, size));
      memset(objects.back(), 0xAA, size);
    }
    const std::function<void()> hold = [&] {
      held = true;
      while (!done) {
        sleep_ms(1);
      }
    };
    on_clock(&hold);
    while (!objects.empty()) {
      nalloc_heap_free(nullptr, objects.back());
      objects.pop_back();
      if (objects.size() == count) {
        nalloc_heap_collect(nullptr);
      }
    }
  });
  while (!held) {
    sleep_ms(1);
  }
  NTEST_CHECK_EQ(in_child(fill_in_child), 0);
  done = true;
  other.join();
  nalloc_heap_free(nullptr, first);
}

// A calloc in the child skips only blocks that are clean, whatever another
// thread was giving back at the fork: a run...
NTEST("ProcessHeap.ChildZeroesARunWhoseReleaseTheForkInterrupted") {
  fork_during_release(LONG_RUN, 1);
}

// ...or an emptied span, whose slots the child must not use either.
NTEST("ProcessHeap.ChildZeroesASpanWhoseReleaseTheForkInterrupted") {
  fork_during_release(32768, 16);
}

// Another thread runs prepare, and then work with a fork at each of its
// instructions: child is called in the child and returns 0 at all of them.
static void fork_at_each_step(const std::function<void()> &prepare,
                              const std::function<void()> &work,
                              const std::function<int()> &child) {
  std::atomic<bool> held = false, over = false, stepped = true;
  std::thread other([&] {
    prepare();
    stepped = single_step(work, [&] {
      held = true;
      while (held) {
      }
    });
    over = true;
  });
  int steps = 0, status = 0, failed = 0;
  while (!over) {
    if (held) {
      ++steps;
      if (status == 0 && (status = in_child(child, 10)) != 0) {
        failed = steps;
      }
      held = false;
    }
  }
  other.join();
  if (!stepped) {
    NTEST_SKIP("no single steps");
  }
  NTEST_CHECK_EQ_MSG(status, 0, "at instruction ", failed, " of ", steps);
  NTEST_CHECK_NE(steps, 0);
}

// Whether allocations of 4000 bytes give all of the slots again, after what
// earlier tests left free. For slots of spans that are not empty: an empty one
// is released, and its memory can serve something else.
static bool comes_back(const std::vector<void *> &slots) {
  std::set<void *> missing(slots.begin(), slots.end());
  for (int k = 0; k < 100000 && !missing.empty(); ++k) {
    missing.erase(nalloc_heap_alloc(nullptr, 4000));
  }
  return missing.empty();
}

// The thread that forked can detach in the child, whatever another thread was
// doing at the fork to give it back a slot.
NTEST("ProcessHeap.ChildDetachesWhenTheForkInterruptedAPostToItsQueue") {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  void *first = nalloc_heap_alloc(nullptr, 100);
  void *second = nalloc_heap_alloc(nullptr, 5000);
  fork_at_each_step(
      [first] {
        // Registered, it keeps the first until it frees one of another word.
        nalloc_heap_free(nullptr, nalloc_heap_alloc(nullptr, 1));
        nalloc_heap_free(nullptr, first);
      },
      [second] { nalloc_heap_free(nullptr, second); },
      [] { return nalloc_heap_detach(nullptr) ? 0 : 1; });
}

// Allocate the slots, of 4000 bytes, in a thread that stays until done.
static std::thread lend(std::vector<void *> &slots,
                        const std::atomic<bool> &done) {
  std::atomic<bool> ready = false;
  std::thread owner([&] {
    for (void *&slot : slots) {
      slot = nalloc_heap_alloc(nullptr, 4000);
    }
    const std::atomic<bool> &stop = done;
    ready = true;
    while (!stop) {
      sleep_ms(1);
    }
  });
  while (!ready) {
    sleep_ms(1);
  }
  return owner;
}

// A slot that the child frees comes back, whatever another thread was doing at
// the fork to give back one of the same word.
NTEST("ProcessHeap.ChildReusesSlotsBesideOneWhoseReturnTheForkInterrupted") {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  std::vector<void *> slots(3); // the last one stays in use
  std::atomic<bool> done = false;
  std::thread owner = lend(slots, done);
  fork_at_each_step([] {}, [&] { nalloc_heap_free(nullptr, slots[0]); },
                    [&] {
                      nalloc_heap_free(nullptr, slots[1]);
                      return comes_back({slots[1]}) ? 0 : 1;
                    });
  done = true;
  owner.join();
  nalloc_heap_free(nullptr, slots[1]);
  nalloc_heap_free(nullptr, slots[2]);
}

// Slots given back to a thread that is not in the child, and that it had not
// taken in, come back there.
NTEST("ProcessHeap.ChildReusesSlotsQueuedToThreadsThatDoNotSurviveFork") {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  std::vector<void *> slots(128), freed;
  std::atomic<bool> done = false;
  std::thread owner = lend(slots, done);
  nalloc_heap_free(nullptr, nalloc_heap_alloc(nullptr, 1)); // registered
  for (size_t i = 0; i < slots.size(); i += 2) { // the others stay in use
    nalloc_heap_free(nullptr, slots[i]);
    freed.push_back(slots[i]);
  }
  nalloc_heap_collect(nullptr); // posts the last ones, too
  NTEST_CHECK_EQ(in_child([&] { return comes_back(freed) ? 0 : 1; }, 10), 0);
  done = true;
  owner.join();
  for (size_t i = 1; i < slots.size(); i += 2) {
    nalloc_heap_free(nullptr, slots[i]);
  }
}

// The maps that fail while a reservation is halved to fit, and the advice a
// kernel without huge pages refuses, are not the caller's errors. In a child,
// since the limit is the process's: the address space it has, and 8 GiB more.
NTEST("Errno.ASuccessfulFirstAllocationLeavesItAlone") {
  if (!forks()) {
    NTEST_SKIP("no fork");
  }
  NTEST_CHECK_EQ(in_child([] {
                   long mapped = process_kib(true);
                   if (mapped < 0) {
                     return 2;
                   }
                   if (!limit_address_space(static_cast<size_t>(mapped) * 1024 +
                                            (size_t(8) << 30))) {
                     return 4;
                   }
                   errno = EDOM;
                   nalloc_heap *heap = nalloc_heap_create(0);
                   void *pointer =
                       heap != nullptr ? nalloc_heap_alloc(heap, 16) : nullptr;
                   return pointer == nullptr ? 3 : errno == EDOM ? 0 : 1;
                 }),
                 0);
}

// Free is not allowed to touch errno, whether or not the pages come back: a
// locked page makes the kernel refuse to take the run's pages back.
NTEST_F(Heap, "Errno.FreeLeavesItAloneWhenTheKernelRefusesThePages") {
  nalloc_heap_retain(heap, 0);  // a free gives back at once
  const size_t size = 16 << 20; // above the blocks a thread keeps
  char *run = static_cast<char *>(alloc(size));
  NTEST_REQUIRE_NE(run, nullptr);
  memset(run, 1, size);
  if (!lock_page(run + (4 << 20), true)) {
    release(run);
    NTEST_SKIP("cannot lock a page");
  }
  errno = EDOM;
  release(run);
  NTEST_CHECK_EQ(errno, EDOM);
  lock_page(run + (4 << 20), false);
}
