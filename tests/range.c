#include "range.h"
#include "check.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    CHECK(atomic_is_lock_free(&f->returned[i]));
  }
  f->span =
      (na_span){f->used, f->returned, fixed ? NULL : f->length, capacity, 0};
}

/* Independent, deliberately slow oracle: inspect individual units. */
static uint32_t reference(const uint64_t *used, uint32_t capacity,
                          uint32_t count, uint32_t alignment) {
  if (count == 0 || count > capacity || alignment == 0 ||
      (alignment & (alignment - 1U)) != 0) {
    return capacity;
  }
  for (uint64_t first = 0; first <= capacity - count; first += alignment) {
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

static void compare(fixture *f, uint32_t count, uint32_t alignment) {
  /* These synthetic maps bypass give(), so invalidate the cached prefix. */
  f->span.hint = 0;
  uint64_t before[WORDS];
  memcpy(before, f->used, sizeof(before));
  uint32_t expected = reference(before, f->span.capacity, count, alignment);
  uint32_t first = na_take(&f->span, count, alignment);
  CHECK(first == expected);
  uint64_t after[WORDS];
  memcpy(after, before, sizeof(after));
  if (first < f->span.capacity) {
    for (uint32_t i = first; i < first + count; ++i) {
      after[i / 64U] |= UINT64_C(1) << (i % 64U);
    }
    CHECK(f->length[first] == count);
  }
  CHECK(memcmp(after, f->used, sizeof(after)) == 0);
  if (first < f->span.capacity) {
    na_give(&f->span, first);
    CHECK(memcmp(before, f->used, sizeof(before)) == 0);
  }
}

static void exhaustive(void) {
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

static void boundaries(void) {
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
  CHECK(na_take(&f.span, 130, 1) == 60); /* Cross three word boundaries. */
  CHECK(na_take(&f.span, 4, 1) == CAPACITY);
  na_post(&f.span, 60);
  CHECK(na_take(&f.span, 130, 1) == CAPACITY); /* Not reusable before drain. */
  CHECK(na_collect(&f.span) == 1);
  CHECK(na_take(&f.span, 130, 1) == 60);
  na_give(&f.span, 60);
  CHECK(f.used[0] == UINT64_MAX >> 4);
  CHECK(f.used[1] == 0 && f.used[2] == 0 && f.used[3] == 0);
}

static void fixed_slots(void) {
  fixture f;
  initialize(&f, CAPACITY, true);
  CHECK(na_take(&f.span, 2, 1) == CAPACITY);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    CHECK(na_take(&f.span, 1, 1) == i);
  }
  CHECK(na_take(&f.span, 1, 1) == CAPACITY);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    na_post(&f.span, i);
  }
  CHECK(na_collect(&f.span) == CAPACITY);
  CHECK(na_collect(&f.span) == 0);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    CHECK(na_take(&f.span, 1, 1) == 0);
    na_give(&f.span, 0);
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
  CHECK(na_take(&m->f.span, count, alignment) == first);
  if (first == CAPACITY) {
    return;
  }
  CHECK(m->length[first] == 0);
  m->length[first] = count;
  for (uint32_t i = first; i < first + count; ++i) {
    CHECK(m->payload[i] == 0);
    m->payload[i] = (unsigned char)(first + 1U);
    m->used[i / 64U] |= UINT64_C(1) << (i % 64U);
  }
}

static void model_give(model *m, uint32_t first) {
  for (uint32_t i = first; i < first + m->length[first]; ++i) {
    CHECK(m->payload[i] == (unsigned char)(first + 1U));
    m->payload[i] = 0;
    m->used[i / 64U] &= ~(UINT64_C(1) << (i % 64U));
  }
  na_give(&m->f.span, first);
  m->length[first] = 0;
}

static void mixed_lifetimes(void) {
  model m = {0};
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
    CHECK(memcmp(m.f.used, m.used, sizeof(m.used)) == 0);
    CHECK(m.f.span.hint <= WORDS);
    for (uint32_t word = 0; word < m.f.span.hint; ++word) {
      CHECK(m.used[word] == UINT64_MAX);
    }
  }
  for (uint32_t first = 0; first < CAPACITY; ++first) {
    if (m.length[first] != 0) {
      model_give(&m, first); /* Includes the survivors; check their contents. */
    }
  }
  CHECK(m.f.span.hint == 0);
}

static void earlier_holes(void) {
  fixture f;
  initialize(&f, CAPACITY, false);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    CHECK(na_take(&f.span, 1, 1) == i);
  }
  CHECK(na_take(&f.span, 1, 1) == CAPACITY); /* Partial final word is full. */
  for (uint32_t i = 10; i < 18; ++i) {
    na_give(&f.span, i);
  }
  for (uint32_t i = 130; i < 170; ++i) {
    na_give(&f.span, i);
  }
  CHECK(na_take(&f.span, 64, 1) == CAPACITY);
  CHECK(na_take(&f.span, 32, 1) == 130);
  CHECK(na_take(&f.span, 8, 1) ==
        10); /* Larger searches must preserve this hole. */
  na_post(&f.span, 3);
  CHECK(na_collect(&f.span) == 1);
  CHECK(na_take(&f.span, 1, 1) == 3); /* Remote drain rewinds the hint too. */
}

typedef struct {
  na_span *span;
  _Atomic uint32_t job;
  unsigned char *payload;
} worker;

static void *return_work(void *argument) {
  worker *w = argument;
  for (;;) {
    uint32_t job = atomic_load_explicit(&w->job, memory_order_acquire);
    if (job == UINT32_MAX) {
      return NULL;
    }
    if (job == 0) {
      continue;
    }
    uint32_t first = job - 1U;
    uint32_t count = w->span->length == NULL ? 1U : w->span->length[first];
    for (uint32_t i = first; i < first + count; ++i) {
      CHECK(w->payload[i] == 1);
      w->payload[i] = 0;
    }
    na_post(w->span, first);
    atomic_store_explicit(&w->job, 0, memory_order_release);
  }
}

static void concurrent(bool fixed) {
  fixture f;
  initialize(&f, CAPACITY, fixed);
  unsigned char payload[CAPACITY] = {0};
  worker workers[WORKERS];
  pthread_t threads[WORKERS];
  for (unsigned i = 0; i < WORKERS; ++i) {
    workers[i].span = &f.span;
    workers[i].payload = payload;
    atomic_init(&workers[i].job, 0);
    CHECK(pthread_create(&threads[i], NULL, return_work, &workers[i]) == 0);
  }
  uint32_t sent = 0;
  uint32_t collected = 0;
  while (collected < 100000) {
    collected += na_collect(&f.span);
    for (unsigned i = 0; i < WORKERS && sent < 100000; ++i) {
      if (atomic_load_explicit(&workers[i].job, memory_order_acquire) != 0) {
        continue;
      }
      uint32_t count = fixed ? 1U : 1U + sent % 70U;
      uint32_t first = na_take(&f.span, count, 1U << (sent % 4U));
      if (first == CAPACITY) {
        continue;
      }
      for (uint32_t j = first; j < first + count; ++j) {
        CHECK(payload[j] == 0);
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
    CHECK(pthread_join(threads[i], NULL) == 0);
  }
  CHECK(sent == collected);
  for (unsigned i = 0; i < WORDS; ++i) {
    CHECK(f.used[i] == 0);
  }
}

static void remote_variable(void) { concurrent(false); }
static void remote_fixed(void) { concurrent(true); }
const na_test_case na_tests[] = {
    {"Exhaustive", exhaustive},          {"Boundaries", boundaries},
    {"FixedSlots", fixed_slots},         {"EarlierHoles", earlier_holes},
    {"MixedLifetimes", mixed_lifetimes}, {"RemoteVariable", remote_variable},
    {"RemoteFixed", remote_fixed}};
const size_t na_test_count = sizeof(na_tests) / sizeof(na_tests[0]);
