//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "internal.h"

#include <errno.h>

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
      left[THREADS / 64]; /* free, its pages not given back */
} stacks;

/* The failed maps and the advice leave errno as it was. */
static void stack_reserve(void) {
  int saved = errno;
  for (size_t n = THREADS; stacks.base == NULL && n >= 64; n /= 2) {
    stacks.base = mem_reserve(n * STACKS);
    stacks.count = stacks.base != NULL ? n : 0;
  }
  errno = saved;
}

/* The lowest free slot, claimed; NULL if none is free. */
char *stack_claim(void) {
  static thread_once_t once = THREAD_ONCE_INIT;
  thread_once(&once, stack_reserve);
  for (size_t w = 0; w < stacks.count / 64; ++w) {
    uint64_t bits = stacks.used[w]; /* claim the lowest clear bit */
    while (~bits != 0 && !atomic_compare_exchange_weak(&stacks.used[w], &bits,
                                                       bits | (bits + 1))) {
    }
    if (~bits != 0) {
      char *slot =
          stacks.base + (w * 64 + (size_t)__builtin_ctzll(~bits)) * STACKS;
      if (mem_commit(slot, STACK_DEEP)) { /* the record and the lanes */
        return slot;
      }
      atomic_fetch_and(&stacks.used[w], ~(~bits & (bits + 1)));
      return NULL;
    }
  }
  return NULL;
}

/* Free the thread's slot, which holds its record: the bit goes last. Its pages
 * wait for stack_purge, since a thread that comes next takes the slot and its
 * pages again. */
void stack_release(thread *t) {
  size_t i = (size_t)((char *)t - stacks.base) / STACKS;
  atomic_fetch_or(&stacks.left[i / 64], UINT64_C(1) << (i % 64));
  atomic_fetch_and(&stacks.used[i / 64], ~(UINT64_C(1) << (i % 64)));
}

/* Give back the pages of the slots left free since the last purge, each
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
        mem_decommit(stacks.base +
                         (w * 64 + (size_t)__builtin_ctzll(m)) * STACKS,
                     STACKS);
      }
      atomic_fetch_and(&stacks.left[w], ~take);
      atomic_fetch_and(&stacks.used[w], ~take);
    }
  }
}
