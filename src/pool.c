#include "internal.h"

/* Bits of blocks i.. that lie in i's word, at most n (at least 1) of them. */
static uint64_t pool_mask(size_t i, size_t n) {
  size_t offset = i & 63, k = 64 - offset < n ? 64 - offset : n;
  return (UINT64_MAX >> (64 - (k ? k : 1))) << offset;
}

static bool pool_busy(const nalloc_heap *heap, size_t i) {
  return heap->bits[i >> 6] >> (i & 63) & 1;
}

/* The pool is a bitmap of blocks in use. A run is claimed word by word with a
 * compare-and-swap, and given back if a word of it turned out to be taken. */
static void pool_unclaim(nalloc_heap *heap, size_t i, size_t n) {
  for (uint64_t m; n != 0; i += (size_t)__builtin_popcountll(m),
                           n -= (size_t)__builtin_popcountll(m)) {
    m = pool_mask(i, n);
    atomic_fetch_and(&heap->bits[i >> 6], ~m);
  }
}

bool pool_claim(nalloc_heap *heap, size_t i, size_t n) {
  size_t k = i;
  for (uint64_t m = 0; k < i + n; k += (size_t)__builtin_popcountll(m)) {
    m = pool_mask(k, i + n - k);
    uint64_t old = heap->bits[k >> 6];
    while ((old & m) == 0 &&
           !atomic_compare_exchange_weak(&heap->bits[k >> 6], &old, old | m)) {
    }
    if ((old & m) != 0) {
      pool_unclaim(heap, i, k - i);
      return false;
    }
  }
  size_t top = heap->top, low = heap->low;
  while (top < i + n &&
         !atomic_compare_exchange_weak(&heap->top, &top, i + n)) {
  }
  size_t end = i + n < heap->split ? i + n : heap->split;
  while (i < heap->split && low < end &&
         !atomic_compare_exchange_weak(&heap->low, &low, end)) {
  }
  return true;
}

/* The first free block from k on, a word of busy blocks at a time; end if
 * there is none before it. */
static size_t pool_free_from(const nalloc_heap *heap, size_t k, size_t end) {
  uint64_t free = 0;
  while (k < end &&
         (free = ~heap->bits[k >> 6] & UINT64_MAX << (k & 63)) == 0) {
    k = (k | 63) + 1;
  }
  return free != 0 ? (k & ~(size_t)63) + (size_t)__builtin_ctzll(free) : k;
}

/* First aligned run of n free blocks, in the part wanted (below split, or on
 * huge pages from it) and then anywhere; a busy block found inside a candidate
 * moves the search past the last busy block of that word, to the next free
 * block. */
size_t pool_take(nalloc_heap *heap, size_t n, size_t align, bool huge) {
  huge = huge && heap->top >= DENSE_AFTER;
#pragma GCC unroll 1
  for (int pass = 0; pass < 2; ++pass) {
    _Atomic size_t *hint = &heap->hint[pass == 0 && huge];
    size_t end = pass == 0 && !huge ? heap->split : heap->blocks;
    size_t start = *hint, i = start;
    while ((i = (i + align - 1) & ~(align - 1)) + n <= end) {
      size_t j = i;
      uint64_t taken = 0;
      while (j < i + n &&
             (taken = heap->bits[j >> 6] & pool_mask(j, i + n - j)) == 0) {
        j += (size_t)__builtin_popcountll(pool_mask(j, i + n - j));
      }
      if (taken == 0 && pool_claim(heap, i, n)) {
        if (i == start) {
          atomic_compare_exchange_strong(hint, &start, i + n);
        }
        return i;
      }
      i = pool_free_from(heap,
                         taken != 0 ? (j & ~(size_t)63) + 64 -
                                          (size_t)__builtin_clzll(taken)
                                    : i + 1,
                         end);
    }
  }
  return SIZE_MAX;
}

/* Milliseconds, never 0, which a block's time of freeing reserves for blocks
 * never freed or given back. */
uint32_t pool_now(void) {
#if defined(NALLOC_NO_CLOCK)
  return 1;
#elif defined(NALLOC_CLOCK)
  return (uint32_t)NALLOC_CLOCK() | 1;
#else
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC_COARSE, &now);
  return (uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000) | 1;
#endif
}

/* Past block i, which has nothing to give back: a word of busy blocks, or the
 * blocks from low up to split, which were never used. */
static size_t pool_skip(const nalloc_heap *heap, size_t i, size_t low) {
  if (i == low && low < heap->split) {
    return heap->split;
  }
  return i + (i % 64 == 0 && heap->bits[i / 64] == UINT64_MAX ? 64 : 1);
}

/* Give back the free blocks that have been free for the delay, having claimed
 * them so that nobody takes them meanwhile; from split, only whole huge pages,
 * since the kernel would fill a partly given back one again. */
void pool_purge(nalloc_heap *heap, uint32_t now) {
  size_t top = heap->top, low = heap->low;
  for (size_t i = 0, j; i < top; i = j) {
    size_t end = i < low ? low : top;
    for (j = i; j < end && !pool_busy(heap, j) && heap->freed[j] != 0 &&
                now - heap->freed[j] >= heap->delay;) {
      ++j;
    }
    size_t whole = i < heap->split ? 0 : CHUNK - 1; /* round in to huge pages */
    size_t from = (i + whole) & ~whole, to = j & ~whole;
    if (j == i) {
      j = pool_skip(heap, i, low);
    } else if (from < to && pool_claim(heap, from, to - from)) {
      if (madvise(heap->base + (from << SHIFT), (to - from) << SHIFT,
                  MADV_DONTNEED) == 0) {
        for (size_t k = from; k < to; ++k) {
          atomic_store_explicit(&heap->freed[k], 0, memory_order_relaxed);
        }
      }
      pool_unclaim(heap, from, to - from);
    }
  }
}

/* Free blocks stay resident for the delay, so a burst of frees followed by
 * allocation does not fault them in again. Blocks that outlive it are given
 * back by the first free after that, at most once per quarter delay. */
__attribute__((noinline)) void pool_give(nalloc_heap *heap, size_t i,
                                         size_t n) {
  uint32_t now = pool_now();
  for (size_t k = 0; k < n; ++k) { /* ordered by unclaim's read-modify-write */
    atomic_store_explicit(&heap->freed[i + k], now, memory_order_relaxed);
  }
  pool_unclaim(heap, i, n);
  for (int part = 0; part < 1 + (i >= heap->split); ++part) {
    size_t hint = heap->hint[part];
    while (i < hint &&
           !atomic_compare_exchange_weak(&heap->hint[part], &hint, i)) {
    }
  }
  uint32_t last = heap->checked;
  if (now - last >= heap->delay / 4 &&
      atomic_compare_exchange_strong(&heap->checked, &last, now)) {
    /* Spans reaped were idle in a list nobody adopted from: not worth a delay.
     */
    pool_purge(heap, heap_reap(heap) >= CHUNK / 4 ? now + heap->delay : now);
  }
}
