//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "internal.h"

#include <sys/mman.h>

/* Every thread's slot, of STACK_BYTES, is a part of one reservation outside the
 * heaps, up to THREADS of them, halved while the map fails: untouched until
 * used, no part of a heap's budget, and neither mapped nor unmapped per thread.
 * A bit per slot marks it in use; a thread claims the lowest free one, so the
 * memory touched follows the most threads alive at once. */
#define STACKS STACK_BYTES
enum { THREADS = 1 << 16 };
static struct {
  char *base;
  size_t count;
  _Atomic uint64_t used[THREADS / 64],
      left[THREADS / 64]; /* free, its rows' pages not given back */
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
char *stack_claim(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, stack_reserve);
  for (size_t w = 0; w < stacks.count / 64; ++w) {
    uint64_t bits = stacks.used[w]; /* claim the lowest clear bit */
    while (~bits != 0 && !atomic_compare_exchange_weak(&stacks.used[w], &bits,
                                                       bits | (bits + 1))) {
    }
    if (~bits != 0) {
      size_t i = w * 64 + (size_t)__builtin_ctzll(~bits);
      return stacks.base + i * STACKS;
    }
  }
  return NULL;
}

/* Free the thread's slot. A record in it is given back with its pages, so the
 * next thread finds it zero; the rows' pages wait for stack_purge, since a
 * thread that comes next takes the slot and its pages again. The record may be
 * in the slot, so the bit goes last. */
void stack_release(thread *t) {
  size_t i = (size_t)(t->slot - stacks.base) / STACKS;
  if ((char *)t == t->slot + STACK_RECORD) {
    uintptr_t from = (uintptr_t)t & ~(uintptr_t)4095,
              to = ((uintptr_t)t + sizeof *t + 4095) & ~(uintptr_t)4095;
    madvise((void *)from, to - from, MADV_DONTNEED);
  }
  atomic_fetch_or(&stacks.left[i / 64], UINT64_C(1) << (i % 64));
  atomic_fetch_and(&stacks.used[i / 64], ~(UINT64_C(1) << (i % 64)));
}

/* Give back the rows' pages of the slots left free since the last purge, each
 * claimed meanwhile so that no thread takes it. */
void stack_purge(void) {
  for (size_t w = 0; w < stacks.count / 64; ++w) {
    uint64_t used = stacks.used[w], take = stacks.left[w] & ~used;
    while (take != 0 &&
           !atomic_compare_exchange_weak(&stacks.used[w], &used, used | take)) {
      take &= ~used;
    }
    if (take != 0) {
      for (uint64_t m = take; m != 0; m &= m - 1) {
        madvise(stacks.base + (w * 64 + (size_t)__builtin_ctzll(m)) * STACKS,
                STACK_RECORD, MADV_DONTNEED);
      }
      atomic_fetch_and(&stacks.left[w], ~take);
      atomic_fetch_and(&stacks.used[w], ~take);
    }
  }
}
