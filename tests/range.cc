#include "support.h"

#include <algorithm>
#include <memory>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

enum { CAPACITY = 193, WORDS = (CAPACITY + 63) / 64, WORKERS = 4 };

typedef struct {
  uint64_t used[WORDS];
  _Atomic uint64_t returned[WORDS];
  uint32_t length[CAPACITY];
  na_span span;
} fixture;

static void initialize(fixture *f, uint32_t capacity, bool fixed) {
  memset(f->used, 0, sizeof(f->used));
  memset(f->length, 0, sizeof(f->length));
  for (unsigned i = 0; i < WORDS; ++i) {
    atomic_init(&f->returned[i], 0);
    EXPECT_TRUE(atomic_is_lock_free(&f->returned[i]));
  }
  f->span = na_span{f->returned, fixed ? nullptr : f->length, capacity, 0, 0};
  na_span_init(&f->span, f->used);
}

/* Independent, deliberately slow oracle: inspect individual units. */
static uint32_t reference(const uint64_t *used, uint32_t capacity,
                          uint32_t count, uint32_t alignment,
                          uint32_t origin = 0) {
  if (count == 0 || count > capacity || alignment == 0 ||
      (alignment & (alignment - 1U)) != 0) {
    return capacity;
  }
  for (uint64_t first = 0; first <= capacity - count; ++first) {
    if ((first + origin) % alignment != 0) {
      continue;
    }
    uint32_t offset = 0;
    while (offset < count && (used[(first + offset) / 64U] &
                              (UINT64_C(1) << ((first + offset) % 64U))) == 0) {
      ++offset;
    }
    if (offset == count) {
      return (uint32_t)first;
    }
  }
  return capacity;
}

static void compare(fixture *f, uint32_t count, uint32_t alignment,
                    uint32_t origin = 0) {
  /* These synthetic maps bypass give(), so invalidate the cached prefix. */
  f->span.hint = 0;
  uint64_t before[WORDS];
  memcpy(before, f->used, sizeof(before));
  uint32_t expected =
      reference(before, f->span.capacity, count, alignment, origin);
  uint32_t first = na_take(&f->span, f->used, count, alignment, origin);
  EXPECT_EQ(first, expected);
  uint64_t after[WORDS];
  memcpy(after, before, sizeof(after));
  if (first < f->span.capacity) {
    for (uint32_t i = first; i < first + count; ++i) {
      after[i / 64U] |= UINT64_C(1) << (i % 64U);
    }
    EXPECT_EQ(f->length[first], count);
  }
  EXPECT_EQ(memcmp(after, f->used, sizeof(after)), 0);
  if (first < f->span.capacity) {
    na_give(&f->span, f->used, first);
    EXPECT_EQ(memcmp(before, f->used, sizeof(before)), 0);
  }
}

TEST(Range, Exhaustive) {
  fixture f;
  initialize(&f, 16, false);
  for (uint64_t occupied = 0; occupied < 65536; ++occupied) {
    f.used[0] = occupied;
    for (uint32_t count = 1; count <= 17; ++count) {
      for (uint32_t alignment = 1; alignment <= 32; alignment *= 2) {
        compare(&f, count, alignment);
      }
    }
  }
}

static uint32_t random_number(uint32_t *seed) {
  *seed ^= *seed << 13;
  *seed ^= *seed >> 17;
  *seed ^= *seed << 5;
  return *seed;
}

TEST(Range, Boundaries) {
  const uint32_t capacities[] = {1, 63, 64, 65, 127, 128, 129, CAPACITY};
  fixture f;
  uint32_t seed = 73;
  for (unsigned c = 0; c < sizeof(capacities) / sizeof(capacities[0]); ++c) {
    initialize(&f, capacities[c], false);
    compare(&f, 0, 1);
    compare(&f, 1, 0);
    compare(&f, 1, 3);
    compare(&f, UINT32_MAX, 1);
    for (uint32_t count = 1; count <= capacities[c] + 1; ++count) {
      compare(&f, count, 1);
      compare(&f, count, UINT32_C(1) << 31);
    }
    for (unsigned trial = 0; trial < 10000; ++trial) {
      for (unsigned word = 0; word < WORDS; ++word) {
        f.used[word] = random_number(&seed);
        f.used[word] |= (uint64_t)random_number(&seed) << 32;
        f.used[word] &= random_number(&seed); /* Include longer empty runs. */
      }
      compare(&f, 1U + random_number(&seed) % (CAPACITY + 1U),
              1U << (random_number(&seed) % 8U));
    }
  }
  initialize(&f, CAPACITY, false);
  f.used[0] = UINT64_MAX >> 4;
  EXPECT_EQ(na_take(&f.span, f.used, 130, 1, 0),
            60); /* Cross three word boundaries. */
  EXPECT_EQ(na_take(&f.span, f.used, 4, 1, 0), CAPACITY);
  na_post(&f.span, 60);
  EXPECT_EQ(na_take(&f.span, f.used, 130, 1, 0),
            CAPACITY); /* Not reusable before drain. */
  EXPECT_EQ(na_collect(&f.span, f.used), 1);
  EXPECT_EQ(na_take(&f.span, f.used, 130, 1, 0), 60);
  na_give(&f.span, f.used, 60);
  EXPECT_EQ(f.used[0], UINT64_MAX >> 4);
  EXPECT_TRUE(f.used[1] == 0 && f.used[2] == 0 && f.used[3] == 0);
}

TEST(Range, AddressOrigin) {
  fixture f;
  initialize(&f, 8, false);
  for (uint64_t occupied = 0; occupied < 256; ++occupied) {
    f.used[0] = occupied;
    for (uint32_t alignment = 1; alignment <= 16; alignment *= 2) {
      for (uint32_t origin = 0; origin < alignment; ++origin) {
        for (uint32_t count = 1; count <= 9; ++count) {
          compare(&f, count, alignment, origin);
        }
      }
    }
  }
  initialize(&f, CAPACITY, false);
  uint32_t seed = 91;
  for (unsigned trial = 0; trial < 10000; ++trial) {
    for (uint64_t &word : f.used) {
      word = (uint64_t)random_number(&seed) << 32U | random_number(&seed);
    }
    compare(&f, 1U + random_number(&seed) % 130U,
            1U << (random_number(&seed) % 32U), random_number(&seed));
  }
  initialize(&f, CAPACITY, false);
  compare(&f, 130, 128, UINT32_MAX - 59U); // Cross words from unit 60.
  EXPECT_EQ(na_take(&f.span, f.used, 64, 128, 1), 127U);
  EXPECT_EQ(na_take(&f.span, f.used, 64, 128, 1), CAPACITY);
  EXPECT_EQ(na_take(&f.span, f.used, 64, 1, 0),
            0U); // Alignment misses preserve holes.
}

TEST(Range, RunCandidatesPreserveFirstFitAndLengths) {
  fixture f;
  for (uint32_t capacity : {63U, 64U, 65U, 127U, 128U, 129U, 193U}) {
    for (uint32_t first = 0; first < capacity; ++first) {
      for (uint32_t count : {1U, 2U, 17U, 63U, 64U, 65U}) {
        initialize(&f, capacity, false);
        for (uint32_t i = 0; i < first; ++i) {
          f.used[i / 64U] |= UINT64_C(1) << (i % 64U);
        }
        // An interior obstruction must use the general first-fit search.
        for (bool obstructed : {false, true}) {
          if (obstructed) {
            uint32_t busy = first + (capacity - first) / 2U;
            f.used[busy / 64U] |= UINT64_C(1) << (busy % 64U);
          }
          std::fill_n(f.length, CAPACITY, UINT32_MAX);
          uint32_t expected = reference(f.used, capacity, count, 1);
          compare(&f, count, 1);
          for (uint32_t i = 0; i < CAPACITY; ++i) {
            EXPECT_EQ(f.length[i], expected < capacity && i == expected
                                       ? count
                                       : UINT32_MAX);
          }
        }
      }
    }
  }
}

TEST(Range, EmptyTracksOccupiedUnits) {
  fixture f;
  for (uint32_t capacity : {0U, 1U, 63U, 64U, 65U, 127U, 128U, 129U, 193U}) {
    for (bool fixed : {false, true}) {
      initialize(&f, capacity, fixed);
      EXPECT_TRUE(na_empty(&f.span, f.used));
      for (uint32_t first = 0; first < capacity; ++first) {
        ASSERT_EQ(na_take(&f.span, f.used, 1, 1, 0), first);
        EXPECT_FALSE(na_empty(&f.span, f.used));
      }
      if (capacity == 0) {
        continue;
      }
      // A survivor in the last word must prevent closing the span.
      for (uint32_t first = 0; first < capacity - 1U; ++first) {
        na_give(&f.span, f.used, first);
        EXPECT_FALSE(na_empty(&f.span, f.used));
      }
      na_post(&f.span, capacity - 1U);
      EXPECT_FALSE(na_empty(&f.span, f.used));
      EXPECT_EQ(na_collect(&f.span, f.used), 1U);
      EXPECT_TRUE(na_empty(&f.span, f.used));
      // Fixed tail sentinels and stale variable lengths are not live objects.
      ASSERT_EQ(na_take(&f.span, f.used, 1, 1, 0), 0U);
      EXPECT_FALSE(na_empty(&f.span, f.used));
      na_give(&f.span, f.used, 0);
      EXPECT_TRUE(na_empty(&f.span, f.used));
    }
  }
}

TEST(Range, FixedSlots) {
  fixture f;
  initialize(&f, CAPACITY, true);
  EXPECT_EQ(na_take(&f.span, f.used, 2, 1, 0), CAPACITY);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    EXPECT_EQ(na_take(&f.span, f.used, 1, 1, 0), i);
  }
  EXPECT_EQ(na_take(&f.span, f.used, 1, 1, 0), CAPACITY);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    na_post(&f.span, i);
  }
  EXPECT_EQ(na_collect(&f.span, f.used), CAPACITY);
  EXPECT_EQ(na_collect(&f.span, f.used), 0);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    EXPECT_EQ(na_take(&f.span, f.used, 1, 1, 0), 0);
    na_give(&f.span, f.used, 0);
  }
}

TEST(Range, InlineFixedNeedsNoExternalOccupancyMap) {
  for (uint32_t capacity : {1U, 2U, 63U, 64U}) {
    SCOPED_TRACE(capacity);
    _Atomic uint64_t returned = 0;
    na_span span{&returned, nullptr, capacity, 0, 0};
    na_span_init(&span, nullptr);
    EXPECT_TRUE(na_empty(&span, nullptr));
    for (uint32_t first = 0; first < capacity; ++first) {
      ASSERT_EQ(na_take_fixed(&span, nullptr), first);
    }
    na_post(&span, capacity - 1U);
    EXPECT_FALSE(na_empty(&span, nullptr));
    EXPECT_EQ(na_take_fixed(&span, nullptr), capacity);
    EXPECT_EQ(na_collect(&span, nullptr), 1U);
    EXPECT_EQ(na_take_fixed(&span, nullptr), capacity - 1U);
    for (uint32_t first = 0; first < capacity; ++first) {
      if (first % 2U == 0) {
        na_give_fixed(&span, nullptr, first);
      } else {
        na_post(&span, first);
      }
    }
    EXPECT_EQ(na_collect(&span, nullptr), capacity / 2U);
    EXPECT_TRUE(na_empty(&span, nullptr));
    // Aligned requests use the same state and preserve holes on a miss.
    uint32_t first = na_take(&span, nullptr, 1, 64, 1);
    EXPECT_EQ(first, capacity == 64 ? 63U : capacity);
    if (first < capacity) {
      na_give(&span, nullptr, first);
    }
    for (uint32_t i = 0; i < capacity; ++i) {
      EXPECT_EQ(na_take(&span, nullptr, 1, 1, 0), i);
    }
    EXPECT_EQ(na_take(&span, nullptr, 1, 1, 0), capacity);
  }
}

static void fixed_lifetimes(na_span *span, uint64_t *used) {
  uint32_t capacity = span->capacity;
  std::vector<uint64_t> model((capacity + 63U) / 64U, UINT64_MAX);
  std::vector<unsigned char> live(capacity, 1);
  uint32_t seed = 197;
  for (uint32_t trial = 0; trial < 5000; ++trial) {
    uint32_t first = random_number(&seed) % capacity;
    if (live[first] == 1) {
      if (trial % 3U == 0) {
        na_post(span, first);
        live[first] = 2;
      } else {
        na_give(span, used, first);
        live[first] = 0;
        model[first / 64U] &= ~(UINT64_C(1) << (first % 64U));
      }
    }
    uint32_t alignment = 1U << (random_number(&seed) % 9U);
    uint32_t origin = random_number(&seed);
    uint32_t expected = reference(model.data(), capacity, 1, alignment, origin);
    uint32_t taken = na_take(span, used, 1, alignment, origin);
    if (alignment == 1 && capacity > 64) {
      // Wide unaligned takes use the current word: any free slot is valid.
      ASSERT_EQ(taken < capacity, expected < capacity);
      expected = taken;
    }
    ASSERT_EQ(taken, expected);
    if (expected < capacity) {
      ASSERT_EQ(live[expected], 0);
      live[expected] = 1;
      model[expected / 64U] |= UINT64_C(1) << (expected % 64U);
    }
    if (trial % 13U == 0) {
      uint32_t pending = 0;
      for (uint32_t i = 0; i < capacity; ++i) {
        if (live[i] == 2) {
          live[i] = 0;
          model[i / 64U] &= ~(UINT64_C(1) << (i % 64U));
          ++pending;
        }
      }
      ASSERT_EQ(na_collect(span, used), pending);
    }
  }
  for (uint32_t first = 0; first < capacity; ++first) {
    if (live[first] == 1) {
      na_give(span, used, first);
    }
  }
  (void)na_collect(span, used);
  std::vector<unsigned char> seen(capacity, 0);
  for (uint32_t i = 0; i < capacity; ++i) {
    uint32_t first = na_take(span, used, 1, 1, 0);
    ASSERT_LT(first, capacity);
    ASSERT_EQ(seen[first], 0);
    seen[first] = 1;
  }
  ASSERT_EQ(na_take(span, used, 1, 1, 0), capacity);
}

TEST(Range, FixedBoundariesAndLifetimes) {
  for (uint32_t capacity : {0U, 1U, 63U, 64U, 65U, 127U, 128U, 129U, 193U,
                            2047U, 2048U, 2049U, 4095U, 4096U, 4097U, 8193U}) {
    SCOPED_TRACE(capacity);
    uint32_t words = (capacity + 63U) / 64U;
    std::vector<uint64_t> used(words);
    auto returned = std::make_unique<_Atomic uint64_t[]>(words);
    for (uint32_t word = 0; word < words; ++word) {
      atomic_init(&returned[word], 0);
    }
    na_span span{returned.get(), nullptr, capacity, 0, 0};
    na_span_init(&span, used.data());
    for (uint32_t first = 0; first < capacity; ++first) {
      ASSERT_EQ(na_take(&span, used.data(), 1, 1, 0), first);
    }
    ASSERT_EQ(na_take(&span, used.data(), 1, 1, 0), capacity);
    if (capacity == 0) {
      continue;
    }
    // Full spans, word boundaries, a partial tail, and the scan fallback.
    for (uint32_t first : {0U, 63U, 64U, 127U, 128U, 4095U, capacity - 1U}) {
      if (first < capacity) {
        na_post(&span, first);
        ASSERT_EQ(na_take(&span, used.data(), 1, 1, 0), capacity);
        ASSERT_EQ(na_collect(&span, used.data()), 1U);
        ASSERT_EQ(na_take(&span, used.data(), 1, 1, 0), first);
        ASSERT_EQ(na_take(&span, used.data(), 1, 1, 0), capacity);
      }
    }
    fixed_lifetimes(&span, used.data());
  }
}

typedef struct {
  fixture f;
  uint64_t used[WORDS];
  uint32_t length[CAPACITY];
  unsigned char payload[CAPACITY];
} model;

static void model_take(model *m, uint32_t count, uint32_t alignment) {
  uint32_t first = reference(m->used, CAPACITY, count, alignment);
  EXPECT_EQ(na_take(&m->f.span, m->f.used, count, alignment, 0), first);
  if (first == CAPACITY) {
    return;
  }
  EXPECT_EQ(m->length[first], 0);
  m->length[first] = count;
  for (uint32_t i = first; i < first + count; ++i) {
    EXPECT_EQ(m->payload[i], 0);
    m->payload[i] = (unsigned char)(first + 1U);
    m->used[i / 64U] |= UINT64_C(1) << (i % 64U);
  }
}

static void model_give(model *m, uint32_t first) {
  for (uint32_t i = first; i < first + m->length[first]; ++i) {
    EXPECT_EQ(m->payload[i], (unsigned char)(first + 1U));
    m->payload[i] = 0;
    m->used[i / 64U] &= ~(UINT64_C(1) << (i % 64U));
  }
  na_give(&m->f.span, m->f.used, first);
  m->length[first] = 0;
}

TEST(Range, MixedLifetimes) {
  model m = {};
  initialize(&m.f, CAPACITY, false);
  for (uint32_t i = 0; i < 192; i += 8) {
    model_take(&m, 8, 1);
  }
  for (uint32_t i = 0; i < 192; i += 8) {
    if (i % 32U != 0) {
      model_give(&m, i);
    }
  }
  uint32_t seed = 197;
  for (unsigned trial = 0; trial < 20000; ++trial) {
    uint32_t first = random_number(&seed) % CAPACITY;
    if ((random_number(&seed) & 1U) == 0) {
      model_take(&m, 1U + random_number(&seed) % 40U,
                 1U << (random_number(&seed) % 8U));
    } else if (m.length[first] != 0 && first % 32U != 0) {
      model_give(&m, first);
    }
    EXPECT_EQ(memcmp(m.f.used, m.used, sizeof(m.used)), 0);
    EXPECT_LE(m.f.span.hint, WORDS);
    for (uint32_t word = 0; word < m.f.span.hint; ++word) {
      EXPECT_EQ(m.used[word], UINT64_MAX);
    }
  }
  for (uint32_t first = 0; first < CAPACITY; ++first) {
    if (m.length[first] != 0) {
      model_give(&m, first); /* Includes the survivors; check their contents. */
    }
  }
  EXPECT_EQ(m.f.span.hint, 0);
}

TEST(Range, EarlierHoles) {
  fixture f;
  initialize(&f, CAPACITY, false);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    EXPECT_EQ(na_take(&f.span, f.used, 1, 1, 0), i);
  }
  EXPECT_EQ(na_take(&f.span, f.used, 1, 1, 0),
            CAPACITY); /* Partial final word is full. */
  for (uint32_t i = 10; i < 18; ++i) {
    na_give(&f.span, f.used, i);
  }
  for (uint32_t i = 130; i < 170; ++i) {
    na_give(&f.span, f.used, i);
  }
  EXPECT_EQ(na_take(&f.span, f.used, 64, 1, 0), CAPACITY);
  EXPECT_EQ(na_take(&f.span, f.used, 32, 1, 0), 130);
  EXPECT_EQ(na_take(&f.span, f.used, 8, 1, 0),
            10); /* Larger searches must preserve this hole. */
  na_post(&f.span, 3);
  EXPECT_EQ(na_collect(&f.span, f.used), 1);
  EXPECT_EQ(na_take(&f.span, f.used, 1, 1, 0),
            3); /* Remote drain rewinds the hint too. */
}

typedef struct {
  na_span *span;
  _Atomic uint32_t job;
  unsigned char *payload;
} worker;

static void return_work(void *argument) {
  worker *w = static_cast<worker *>(argument);
  for (;;) {
    uint32_t job = atomic_load_explicit(&w->job, memory_order_acquire);
    if (job == UINT32_MAX) {
      return;
    }
    if (job == 0) {
      continue;
    }
    uint32_t first = job - 1U;
    uint32_t count = w->span->length == nullptr ? 1U : w->span->length[first];
    for (uint32_t i = first; i < first + count; ++i) {
      EXPECT_EQ(w->payload[i], 1);
      w->payload[i] = 0;
    }
    na_post(w->span, first);
    atomic_store_explicit(&w->job, 0, memory_order_release);
  }
}

static void concurrent(bool fixed, uint32_t capacity = CAPACITY) {
  fixture f;
  initialize(&f, capacity, fixed);
  unsigned char payload[CAPACITY] = {};
  worker workers[WORKERS];
  pthread_t threads[WORKERS];
  for (unsigned i = 0; i < WORKERS; ++i) {
    workers[i].span = &f.span;
    workers[i].payload = payload;
    atomic_init(&workers[i].job, 0);
    EXPECT_EQ(pthread_create(&threads[i], nullptr, run_thread<return_work>,
                             &workers[i]),
              0);
  }
  uint32_t sent = 0;
  uint32_t collected = 0;
  while (collected < 100000) {
    collected += na_collect(&f.span, f.used);
    for (unsigned i = 0; i < WORKERS && sent < 100000; ++i) {
      if (atomic_load_explicit(&workers[i].job, memory_order_acquire) != 0) {
        continue;
      }
      uint32_t count = fixed ? 1U : 1U + sent % 70U;
      uint32_t first = na_take(&f.span, f.used, count, 1U << (sent % 4U), 0);
      if (first == capacity) {
        continue;
      }
      for (uint32_t j = first; j < first + count; ++j) {
        EXPECT_EQ(payload[j], 0);
        payload[j] = 1;
      }
      atomic_store_explicit(&workers[i].job, first + 1U, memory_order_release);
      ++sent;
    }
  }
  for (unsigned i = 0; i < WORKERS; ++i) {
    while (atomic_load_explicit(&workers[i].job, memory_order_acquire) != 0) {
    }
    atomic_store_explicit(&workers[i].job, UINT32_MAX, memory_order_release);
    EXPECT_EQ(pthread_join(threads[i], nullptr), 0);
  }
  EXPECT_EQ(sent, collected);
  EXPECT_TRUE(na_empty(&f.span, f.used));
  for (unsigned i = 0; i < WORDS; ++i) {
    uint64_t tail = fixed && capacity > 64 && i == WORDS - 1
                        ? UINT64_MAX << (capacity % 64)
                        : 0;
    EXPECT_EQ(f.used[i], tail);
  }
}

TEST(Range, RemoteVariable) { concurrent(false); }
TEST(Range, RemoteFixed) { concurrent(true); }
TEST(Range, RemoteInlineFixed) { concurrent(true, 64); }
