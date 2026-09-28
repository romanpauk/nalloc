#include "internal.h"

#include <sys/mman.h>

/* Every thread's recycled slots, followed by the record of a heap other than
 * the process heap, take STACKS bytes of one reservation outside the heaps, up
 * to THREADS of them, halved while the map fails: untouched until used, no part
 * of a heap's budget, and neither mapped nor unmapped per thread. A bit per
 * slot marks it in use; a thread claims the lowest free one, so the memory
 * touched follows the most threads alive at once. */
#define STACKS                                                                 \
  (((SMALL * (512 + DEEP) + ((CLASSES - SMALL) * 65 + 7) / 8 * 8) *            \
        sizeof(void *) +                                                       \
    sizeof(thread) + 4095) &                                                   \
   ~(size_t)4095)
enum { THREADS = 1 << 16 };
static struct {
  char *base;
  size_t count;
  _Atomic uint64_t used[THREADS / 64];
} stacks;

static void stack_reserve(void) {
  for (size_t n = THREADS; stacks.base == NULL && n >= 64; n /= 2) {
    void *map = mmap(NULL, n * STACKS, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (map != MAP_FAILED) {
      madvise(map, n * STACKS, MADV_NOHUGEPAGE);
      stacks.base = map;
      stacks.count = n;
    }
  }
}

/* The lowest free slot, claimed; NULL if none is free. */
void **stack_claim(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, stack_reserve);
  for (size_t w = 0; w < stacks.count / 64; ++w) {
    uint64_t bits = stacks.used[w]; /* claim the lowest clear bit */
    while (~bits != 0 && !atomic_compare_exchange_weak(&stacks.used[w], &bits,
                                                       bits | (bits + 1))) {
    }
    if (~bits != 0) {
      size_t i = w * 64 + (size_t)__builtin_ctzll(~bits);
      return (void **)(stacks.base + i * STACKS);
    }
  }
  return NULL;
}

/* Give back the whole pages of class c's recycled slots past keep, up to its
 * depth: only a class that went deep has any, and the page it shares with the
 * next class stays. */
__attribute__((noinline)) void stack_trim(thread *t, unsigned c,
                                          uint32_t keep) {
  uintptr_t from = ((uintptr_t)(t->row[c] + keep) + 4095) & ~(uintptr_t)4095;
  uintptr_t to = (uintptr_t)t->end[c] & ~(uintptr_t)4095;
  if (to > from) {
    madvise((void *)from, to - from, MADV_DONTNEED);
  }
}

/* Free the thread's slot; the next thread starts shallow. The record may be in
 * the slot, so the bit goes last. */
void stack_release(thread *t) {
#pragma GCC unroll 1
  for (unsigned c = 0; c < SMALL; ++c) {
    stack_trim(t, c, 4096 / sizeof(void *));
  }
  size_t i = (size_t)((char *)t->row[0] - stacks.base) / STACKS;
  atomic_fetch_and(&stacks.used[i / 64], ~(UINT64_C(1) << (i % 64)));
}
