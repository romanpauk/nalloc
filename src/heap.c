#define _GNU_SOURCE
#include "heap.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

/* A heap is one reserved region of 64-KiB blocks. A span is a run of blocks
 * holding slots of one size class, owned by one thread; a large allocation is
 * a run of blocks of its own. route maps a block to its span, desc holds the
 * span descriptors and bits marks blocks in use. */
enum { SHIFT = 16, BLOCK = 1 << SHIFT, CHUNK = 32 }; /* CHUNK: a huge page */
/* Blocks a heap uses before dense memory asks for huge pages: below, a mostly
 * empty huge page would be much of the process. */
enum { DENSE_AFTER = 256 };

/* Keys 0..CLASSES-1 are strides: multiples of 16 through 128, then four per
 * power of two up to MAX_FIXED. Larger requests are large runs. */
enum { CLASSES = 56, LARGE = CLASSES, MAX_FIXED = 512 << 10 };

/* Strides from BIG up have at most 64 slots per span and track them as bits.
 * The SMALL classes below it keep up to DEEP recycled slots, the rest 64. */
enum { SMALL = 19, DEEP = 4096 };
enum { BIG = 1024, ALIGN = 1 << 30, PROCESS_SHIFT = 38, HEAP_SHIFT = 34 };

/* Span events an empty span may stay, and within which a class that opens a
 * span again after releasing its spans at once should have kept them; the free
 * blocks kept resident. */
enum { IDLE = 64, REUSE = 32, DELAY = 20, CACHED_RUN = 128 };
/* Blocks the classes of all threads may keep: keeping pays in a program, not
 * again in every thread. */
enum { KEPT = 128 };

typedef struct span {
  /* Free slots, never written into freed memory. Big strides: a bit per slot,
   * and returned has the slots other threads gave back. Small strides: a bit
   * per word of the block's free-slot bits (the heap's loc array) that has any
   * set; other threads give back into the block's ret words. */
  uint64_t mask;
  _Atomic uint64_t returned;
  char *bump, *last; /* Small: slots not yet carved. Big: bump is the data. */
  uint32_t used, stride, stamp;
  uint32_t blocks : 24, cls : 8;
  struct span *next; /* Ring of the owner's spans of this class. */
  _Atomic(void *) owner;
} span;
_Static_assert(sizeof(span) == 64, "one cache line per descriptor");

struct nalloc_heap {
  pthread_key_t key;
  char *base, *map;
  size_t size, blocks, length, align; /* align: of the base */
  size_t split; /* Blocks from here up may be huge pages, or none if blocks. */
  _Atomic size_t hint[2],   /* Lowest block that may be free, and from split. */
      top;                  /* Blocks ever used. */
  uint32_t delay;           /* Milliseconds a free block stays. */
  _Atomic uint32_t checked; /* When free blocks were last given back. */
  span **route, *desc;
  _Atomic(span *) orphans;
  _Atomic uint64_t *ret; /* 64 words of returned-slot bits per block. */
  uint64_t *loc;         /* 64 words of free-slot bits per block. */
  _Atomic uint64_t *bits;
  _Atomic uint32_t
      *freed; /* When each free block was freed, in ms; 0 if clean. */
  _Atomic size_t threads;
  _Atomic size_t kept; /* Blocks the keeping classes of all threads hold. */
};

/* One thread's state in one heap. Its recycled slots, up to room per class,
 * live in blocks of the heap that stay untouched until used. */
typedef struct thread {
  nalloc_heap *heap;
  span *cur[CLASSES];
  uint32_t n[CLASSES];
  uint32_t room[CLASSES];
  void **row[CLASSES]; /* Each class's recycled slots: rows of 64 in a block. */
  span *spare;         /* A large run kept for the next request of its size. */
  span *plain[CLASSES]; /* Big classes' unpadded spans, for aligned requests. */
  _Atomic uint64_t *pend; /* Returns to another thread's span not posted yet: */
  uint64_t pend_bits;     /* bits of one word, posted when a return needs
                             another word or the slow path runs. */
  uint32_t tick;
  uint64_t emptied; /* Classes whose spans a free left empty. */
  uint64_t keep;    /* Classes that came back soon after releasing at once. */
  uint32_t charge[CLASSES]; /* Blocks a class let go of when it last did at
                               once: what keeping holds, charged to the heap. */
  uint64_t dry; /* Classes whose recycled slots ran out since they grew. */
  uint32_t released[CLASSES]; /* The tick of each class's last such release. */
  bool live;
} thread;
/* Every thread's recycled slots, followed by the record of a heap other than
 * the process heap, take STACKS bytes of one reservation outside the heaps, up
 * to THREADS of them, halved while the map fails: untouched until used, no part
 * of a heap's budget, and neither mapped nor unmapped per thread. A bit per
 * slot marks it in use; a thread claims the lowest free one, so the memory
 * touched follows the most threads alive at once. */
#define STACKS                                                                 \
  (((SMALL * DEEP + (CLASSES - SMALL) * 64) * sizeof(void *) +                 \
    sizeof(thread) + 4095) &                                                   \
   ~(size_t)4095)
enum { THREADS = 1 << 16 };
static struct {
  char *base;
  size_t count;
  _Atomic uint64_t used[THREADS / 64];
} stacks;

static nalloc_heap process = {.delay = DELAY};
static _Thread_local thread here; /* This thread's state in the process heap. */
static _Thread_local thread *last; /* ...and in the last other heap it used. */

/* Bits of blocks i.. that lie in i's word, at most n (at least 1) of them. */
static uint64_t word_mask(size_t i, size_t n) {
  size_t offset = i & 63, k = 64 - offset < n ? 64 - offset : n;
  return (UINT64_MAX >> (64 - (k ? k : 1))) << offset;
}

static bool busy(const nalloc_heap *heap, size_t i) {
  return heap->bits[i >> 6] >> (i & 63) & 1;
}

/* The pool is a bitmap of blocks in use. A run is claimed word by word with a
 * compare-and-swap, and given back if a word of it turned out to be taken. */
static void unclaim(nalloc_heap *heap, size_t i, size_t n) {
  for (uint64_t m; n != 0; i += (size_t)__builtin_popcountll(m),
                           n -= (size_t)__builtin_popcountll(m)) {
    m = word_mask(i, n);
    atomic_fetch_and(&heap->bits[i >> 6], ~m);
  }
}

static bool claim(nalloc_heap *heap, size_t i, size_t n) {
  size_t k = i;
  for (uint64_t m = 0; k < i + n; k += (size_t)__builtin_popcountll(m)) {
    m = word_mask(k, i + n - k);
    uint64_t old = heap->bits[k >> 6];
    while ((old & m) == 0 &&
           !atomic_compare_exchange_weak(&heap->bits[k >> 6], &old, old | m)) {
    }
    if ((old & m) != 0) {
      unclaim(heap, i, k - i);
      return false;
    }
  }
  size_t top = heap->top;
  while (top < i + n &&
         !atomic_compare_exchange_weak(&heap->top, &top, i + n)) {
  }
  return true;
}

/* First aligned run of n free blocks, in the part wanted (below split, or on
 * huge pages from it) and then anywhere; a busy block found inside a candidate
 * moves the search past the last busy block of that word. */
static size_t pool_take(nalloc_heap *heap, size_t n, size_t align, bool huge) {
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
             (taken = heap->bits[j >> 6] & word_mask(j, i + n - j)) == 0) {
        j += (size_t)__builtin_popcountll(word_mask(j, i + n - j));
      }
      if (taken == 0 && claim(heap, i, n)) {
        if (i == start) {
          atomic_compare_exchange_strong(hint, &start, i + n);
        }
        return i;
      }
      i = taken != 0 ? (j & ~(size_t)63) + 64 - (size_t)__builtin_clzll(taken)
                     : i + 1;
    }
  }
  return SIZE_MAX;
}

static uint32_t now_ms(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC_COARSE, &now);
  return (uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000) | 1;
}

/* Give back the free blocks that have been free for the delay, having claimed
 * them so that nobody takes them meanwhile; from split, only whole huge pages,
 * since the kernel would fill a partly given back one again. */
static void purge(nalloc_heap *heap, uint32_t now) {
  size_t top = heap->top;
  for (size_t i = 0, j; i < top; i = j) {
    size_t end = i < heap->split && heap->split < top ? heap->split : top;
    for (j = i; j < end && !busy(heap, j) && heap->freed[j] != 0 &&
                now - heap->freed[j] >= heap->delay;) {
      ++j;
    }
    size_t whole = i < heap->split ? 0 : CHUNK - 1; /* round in to huge pages */
    size_t from = (i + whole) & ~whole, to = j & ~whole;
    if (j == i) {
      j = i + (i % 64 == 0 && heap->bits[i / 64] == UINT64_MAX ? 64 : 1);
    } else if (from < to && claim(heap, from, to - from)) {
      if (madvise(heap->base + (from << SHIFT), (to - from) << SHIFT,
                  MADV_DONTNEED) == 0) {
        for (size_t k = from; k < to; ++k) {
          atomic_store_explicit(&heap->freed[k], 0, memory_order_relaxed);
        }
      }
      unclaim(heap, from, to - from);
    }
  }
}

/* Free blocks stay resident for the delay, so a burst of frees followed by
 * allocation does not fault them in again. Blocks that outlive it are given
 * back by the first free after that, at most once per quarter delay. */
static void pool_give(nalloc_heap *heap, size_t i, size_t n) {
  uint32_t now = now_ms();
  for (size_t k = 0; k < n; ++k) { /* ordered by unclaim's read-modify-write */
    atomic_store_explicit(&heap->freed[i + k], now, memory_order_relaxed);
  }
  unclaim(heap, i, n);
  for (int part = 0; part < 1 + (i >= heap->split); ++part) {
    size_t hint = heap->hint[part];
    while (i < hint &&
           !atomic_compare_exchange_weak(&heap->hint[part], &hint, i)) {
    }
  }
  uint32_t last = heap->checked;
  if (now - last >= heap->delay / 4 &&
      atomic_compare_exchange_strong(&heap->checked, &last, now)) {
    purge(heap, now);
  }
}

static void thread_exit(void *);

/* Reserve the region: size bytes rounded up to a block, 1 MiB to 128 TiB
 * (EINVAL otherwise), or for size 0 the largest of fallback halved down to
 * 1 GiB that maps. The base is aligned to the largest power of two up to 1 GiB
 * that fits in the size. The reservation is not memory: nothing is committed
 * or touched until used. */
static bool reserve(nalloc_heap *heap, size_t size, size_t fallback) {
  if (size != 0 && (size < (1 << 20) || size > (size_t)1 << 47)) {
    errno = EINVAL;
    return false;
  }
  size = (size + BLOCK - 1) & ~(size_t)(BLOCK - 1);
  size_t least = size != 0 ? size : ALIGN;
  for (size = size != 0 ? size : fallback; heap->base == NULL && size >= least;
       size /= 2) {
    size_t blocks = size >> SHIFT, align = ALIGN;
    while (align > size) {
      align /= 2;
    }
    size_t meta =
        blocks * (sizeof(span *) + sizeof(span) + 1024 + sizeof(uint32_t)) +
        (blocks + 63) / 64 * sizeof(uint64_t);
    heap->length = meta + size + align;
    heap->map = mmap(NULL, heap->length, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (heap->map == MAP_FAILED) {
      continue;
    }
    madvise(heap->map, heap->length, MADV_NOHUGEPAGE);
    heap->route = (span **)heap->map;
    heap->desc = (span *)(heap->route + blocks);
    heap->ret = (_Atomic uint64_t *)(heap->desc + blocks);
    heap->loc = (uint64_t *)(heap->ret + blocks * 64);
    heap->freed = (_Atomic uint32_t *)(heap->loc + blocks * 64);
    heap->bits = (_Atomic uint64_t *)(heap->freed + blocks);
    heap->blocks = blocks;
    heap->size = size;
    heap->align = align;
    pthread_key_create(&heap->key, thread_exit);
    heap->base = (char *)(((uintptr_t)heap->map + meta + align - 1) &
                          ~(uintptr_t)(align - 1));
    /* Past a sixteenth, between 64 MiB and 4 GiB, blocks ask for huge pages;
     * a heap with fewer than four huge pages left has none. */
    size_t small = blocks / 16 < 1024    ? 1024
                   : blocks / 16 > 65536 ? 65536
                                         : blocks / 16 & ~(size_t)(CHUNK - 1);
    heap->split = heap->hint[1] = small + 4 * CHUNK <= blocks ? small : blocks;
    madvise(heap->base + (heap->split << SHIFT),
            (blocks - heap->split) << SHIFT, MADV_HUGEPAGE);
  }
  return heap->base != NULL;
}

/* After fork only the calling thread exists in the child, so nothing is in
 * flight and what the others held can be reclaimed: the bitmap is rebuilt from
 * the spans and runs that exist, and the spans of the other threads are
 * abandoned for the caller to adopt. */
static void fork_child(void) {
  nalloc_heap *heap = &process;
  memset((void *)heap->bits, 0, (heap->top + 63) / 64 * sizeof(uint64_t));
  heap->orphans = NULL; /* rebuilt below, spans abandoned before included */
  for (size_t i = 0; i < heap->top; ++i) {
    span *s = heap->route[i];
    if (s != &heap->desc[i]) {
      continue;
    }
    claim(heap, i, s->blocks);
    i += s->blocks - 1;
    if (s->cls != LARGE && s->owner != &here) {
      s->owner = NULL;
      s->next = heap->orphans;
      heap->orphans = s;
    }
  }
  heap->hint[0] = 0;
  heap->hint[1] = heap->split;
}

/* NALLOC_HEAP_SIZE sizes the process heap: bytes, with an optional K, M, G or
 * T suffix for powers of 1024. */
static void boot_process(void) {
  const char *text = getenv("NALLOC_HEAP_SIZE"), *unit;
  char *end = NULL;
  size_t size = text != NULL ? strtoull(text, &end, 10) : 0;
  if (size != 0 && *end != '\0' && (unit = strchr("KMGT", *end)) != NULL) {
    unsigned shift = (unsigned)(unit - "KMGT" + 1) * 10;
    size = size <= SIZE_MAX >> shift ? size << shift : SIZE_MAX;
  }
  reserve(&process, size, (size_t)1 << PROCESS_SHIFT);
  pthread_atfork(NULL, NULL, fork_child);
}

/* The process heap is reserved by its first allocation. */
static bool boot(nalloc_heap *heap) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  if (heap == &process) {
    pthread_once(&once, boot_process);
  }
  return heap->base != NULL;
}

static void release(nalloc_heap *heap, span *s) {
  size_t i = (size_t)(s - heap->desc);
  for (uint64_t m = s->stride < BIG ? s->mask : 0; m != 0; m &= m - 1) {
    heap->loc[i * 64 + (size_t)__builtin_ctzll(m)] = 0; /* clean for reuse */
  }
  heap->route[i] = NULL; /* the rest name s until reused, but are never read */
  pool_give(heap, i, s->blocks);
}

static inline uint32_t size_of(unsigned c) {
  return c < 8 ? (c + 1) * 16 : (5U + c % 4) << (c / 4 + 3);
}

/* Big strides are a cache line longer than their size, which is a multiple of
 * 1 KiB: slots one stride apart then start on different cache sets, and the
 * same offset in many equal objects, walked in turn, does not evict itself. */
static inline uint32_t stride_of(unsigned c) {
  return size_of(c) < BIG ? size_of(c) : size_of(c) + 64;
}

/* A class's recycled slots start at 64, or 64 KiB of them for larger strides,
 * and double, up to DEEP below BIG strides and 64 from there, each time frees
 * overflow them after they ran out. */
static uint32_t least_room(unsigned c) {
  uint32_t r = 65536 / size_of(c);
  return size_of(c) <= 4096 ? 64 : r ? r : 1;
}

/* Classes of requests up to 1 KiB by (n + 15) / 16: every class boundary there
 * is a multiple of 16. */
static const uint8_t small_class[65] = {
    0,  0,  1,  2,  3,  4,  5,  6,  7,  8,  8,  9,  9,  10, 10, 11, 11,
    12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 16,
    16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 17, 17, 17, 18, 18,
    18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19};

/* The class of a request above 128 bytes. On x86 bsr keeps its destination for
 * a zero source, so it waits for whatever that register held, often the result
 * of the previous call: it starts from a cleared register instead. */
static inline unsigned class_of(size_t n) {
  size_t top = 0;
#if defined(__x86_64__)
  __asm__("bsr %1, %0" : "+r"(top) : "r"(n - 1));
#else
  top = 63U - (unsigned)__builtin_clzll(n - 1);
#endif
  unsigned shift = (unsigned)top - 2U;
  return 4 * shift + (unsigned)((n - 1) >> shift) - 16;
}

static inline bool space(const span *s) {
  return s->mask || (s->stride < BIG && s->bump <= s->last);
}

/* Move the freed slots of one word of a small span, as many as the thread's
 * recycled row of the class takes, onto that row, and return one of them. */
static __attribute__((noinline, returns_nonnull)) void *
take_freed(nalloc_heap *heap, thread *t, span *s, uint64_t m) {
  unsigned c = s->cls;
  size_t block = (size_t)(s - heap->desc), w = (size_t)__builtin_ctzll(m);
  uint64_t *word = &heap->loc[block * 64 + w], bits = *word;
  char *data = heap->base + (block << SHIFT) + w * 64 * s->stride;
  uint32_t n = t->n[c], first = n;
  do {
    t->row[c][n++] = data + (size_t)__builtin_ctzll(bits) * s->stride;
    bits &= bits - 1;
  } while (bits != 0 && n < t->room[c]);
  *word = bits;
  s->mask = bits != 0 ? m : m & (m - 1);
  s->used += n - first;
  t->n[c] = n - 1;
  return t->row[c][n - 1];
}

/* A free slot of the span, a freed one before a fresh one; NULL if none. */
static inline void *take(nalloc_heap *heap, thread *t, span *s) {
  uint64_t m = s->mask;
  if (s->stride >= BIG) {
    if (m == 0) {
      return NULL;
    }
    s->mask = m & (m - 1);
    s->used++;
    return s->bump + (size_t)__builtin_ctzll(m) * s->stride;
  }
  if (m != 0) {
    return take_freed(heap, t, s, m);
  }
  if (s->bump > s->last) {
    return NULL;
  }
  void *p = s->bump;
  s->bump += s->stride;
  s->used++;
  return p;
}

/* Take over what other threads returned to the span. */
static void collect(nalloc_heap *heap, span *s) {
  if (s->stride >= BIG) {
    if (atomic_load_explicit(&s->returned, memory_order_relaxed) != 0) {
      uint64_t m =
          atomic_exchange_explicit(&s->returned, 0, memory_order_acquire);
      s->mask |= m;
      s->used -= (uint32_t)__builtin_popcountll(m);
    }
    return;
  }
  size_t block = (size_t)(s - heap->desc);
  size_t words = (((size_t)BLOCK / s->stride) + 63) / 64;
  for (size_t w = 0; w < words; ++w) {
    _Atomic uint64_t *word = &heap->ret[block * 64 + w];
    if (atomic_load_explicit(word, memory_order_relaxed) == 0) {
      continue;
    }
    uint64_t bits = atomic_exchange_explicit(word, 0, memory_order_acquire);
    heap->loc[block * 64 + w] |= bits;
    s->mask |= UINT64_C(1) << w;
    s->used -= (uint32_t)__builtin_popcountll(bits);
  }
}

/* ceil(2^32 / stride) of the classes below BIG: for offsets within a block the
 * product, shifted down by 32, is the exact quotient. */
static const uint32_t small_inverse[CLASSES] = {
    268435456, 134217728, 89478486, 67108864, 53687092, 44739243, 38347923,
    33554432,  26843546,  22369622, 19173962, 16777216, 13421773, 11184811,
    9586981,   8388608,   6710887,  5592406,  4793491};

/* The slot number of p in its span: small spans are one block, and big ones
 * start at their bump pointer. */
static inline size_t slot_of(const nalloc_heap *heap, const span *s,
                             const void *p) {
  if (s->stride < BIG) {
    uint64_t off = (uintptr_t)p - (uintptr_t)heap->base & (BLOCK - 1);
    return (off * small_inverse[s->cls]) >> 32;
  }
  return (uint32_t)((const char *)p - s->bump) / s->stride;
}

/* Return a slot of a small span to its free bits. */
static inline void give_small(nalloc_heap *heap, thread *t, span *s, void *p) {
  uint64_t off = (uintptr_t)p - (uintptr_t)heap->base & (BLOCK - 1);
  size_t slot = (off * small_inverse[s->cls]) >> 32;
  heap->loc[(size_t)(s - heap->desc) * 64 + slot / 64] |= UINT64_C(1)
                                                          << (slot % 64);
  s->mask |= UINT64_C(1) << (slot / 64);
  t->emptied |= (uint64_t)(--s->used == 0) << s->cls;
}

/* Return a slot to its span; the caller owns the span. A span left empty
 * names its class for the next slow path to release. */
static inline void give(nalloc_heap *heap, thread *t, span *s, void *p) {
  if (s->stride < BIG) {
    give_small(heap, t, s, p);
    return;
  }
  s->mask |= UINT64_C(1) << slot_of(heap, s, p);
  t->emptied |= (uint64_t)(--s->used == 0) << s->cls;
}

static void ring_add(thread *t, span *s) {
  span *cur = t->cur[s->cls];
  if (cur) {
    s->next = cur->next;
    cur->next = s;
  } else {
    s->next = s;
  }
}

/* Walk a class's ring: collect returns, release empties observed empty for
 * idle ticks, and, if wanted, stop at the first span with room. */
static void unkeep(nalloc_heap *heap, thread *t, unsigned c) {
  if (t->keep >> c & 1) {
    atomic_fetch_sub_explicit(&heap->kept, t->charge[c], memory_order_relaxed);
    t->keep &= ~(UINT64_C(1) << c);
  }
}

/* A class that opens a span soon after releasing its spans at once keeps them
 * from now on, if the heap's budget for kept blocks has room for what it let
 * go of. */
static void keep(nalloc_heap *heap, thread *t, unsigned c) {
  if (t->released[c] != 0 && t->tick - t->released[c] < REUSE &&
      (t->keep >> c & 1) == 0 && heap->kept + t->charge[c] <= KEPT) {
    atomic_fetch_add_explicit(&heap->kept, t->charge[c], memory_order_relaxed);
    t->keep |= UINT64_C(1) << c;
  }
}

static span *visit(nalloc_heap *heap, thread *t, unsigned c, unsigned budget,
                   bool want, uint32_t idle) {
  span *cur = t->cur[c], *prev = cur, *s = cur;
  while (s != NULL && budget-- != 0) {
    collect(heap, s);
    if (s != cur) {
      s->stamp = s->used != 0 ? 0 : s->stamp != 0 ? s->stamp : t->tick;
    }
    if (s != cur && s != t->plain[c] && s->used == 0 &&
        t->tick - s->stamp >= idle) {
      prev->next = s->next;
      release(heap, s);
      unkeep(heap, t, c); /* idled out: it did not come back */
      s = prev->next;
    } else {
      if (want && space(s)) {
        s->stamp = 0;
        return s;
      }
      prev = s;
      s = s->next;
    }
    if (s == cur) {
      break;
    }
  }
  return NULL;
}

/* Give a class's recycled slots back to their spans, keeping the newest. */
static void drain(nalloc_heap *heap, thread *t, unsigned c, unsigned keep) {
  while (t->n[c] > keep) {
    void *p = t->row[c][--t->n[c]];
    give(heap, t, heap->route[(size_t)((char *)p - heap->base) >> SHIFT], p);
  }
}

/* Post the returns the thread has gathered for one word of another's span. */
static void publish(thread *t) {
  if (t->pend != NULL) {
    atomic_fetch_or_explicit(t->pend, t->pend_bits, memory_order_release);
    t->pend = NULL;
    t->pend_bits = 0;
  }
}

/* Return the thread's recycled slots, kept run and empty spans; on exit,
 * abandon the rest for another thread of the heap to adopt. */
static void flush(nalloc_heap *heap, thread *t, bool exiting) {
  publish(t);
  if (t->spare) {
    release(heap, t->spare);
    t->spare = NULL;
  }
  for (unsigned c = 0; c < CLASSES; ++c) {
    unkeep(heap, t, c);
    drain(heap, t, c, 0);
    span *start = t->cur[c], *s = start;
    t->cur[c] = NULL;
    t->plain[c] = NULL;
    while (s != NULL) {
      span *next = s->next;
      collect(heap, s);
      if (s->used == 0) {
        release(heap, s);
      } else if (exiting) {
        atomic_store_explicit(&s->owner, NULL, memory_order_release);
        s->next = heap->orphans;
        while (!atomic_compare_exchange_weak(&heap->orphans, &s->next, s)) {
        }
      } else {
        ring_add(t, s);
        t->cur[c] = s;
      }
      s = next == start ? NULL : next;
    }
  }
}

/* Take over every abandoned span. */
static void adopt(nalloc_heap *heap, thread *t) {
  span *s = atomic_exchange(&heap->orphans, NULL);
  for (span *next; s != NULL; s = next) {
    next = s->next;
    atomic_store_explicit(&s->owner, t, memory_order_relaxed);
    collect(heap, s);
    s->stamp = 0;
    if (s->used == 0) {
      release(heap, s);
    } else {
      ring_add(t, s);
      t->cur[s->cls] = s;
    }
  }
}

/* Give back the pages of class c's recycled slots past keep, up to its depth:
 * only a class that went deep has any. */
static __attribute__((noinline)) void trim(thread *t, unsigned c,
                                           uint32_t keep) {
  uintptr_t from = ((uintptr_t)(t->row[c] + keep) + 4095) & ~(uintptr_t)4095;
  uintptr_t to =
      ((uintptr_t)(t->row[c] + t->room[c]) + 4095) & ~(uintptr_t)4095;
  if (to > from) {
    madvise((void *)from, to - from, MADV_DONTNEED);
  }
}

/* Runs at thread exit, and on detach, on the exiting thread. The record may be
 * the mapping's own, so the mapping goes last. */
static void thread_exit(void *argument) {
  thread *t = argument;
  nalloc_heap *heap = t->heap;
  flush(heap, t, true);
#pragma GCC unroll 1
  for (unsigned c = 0; c < SMALL; ++c) { /* the next thread starts shallow */
    trim(t, c, 4096 / sizeof(void *));
  }
  t->live = false;
  last = last == t ? NULL : last;
  atomic_fetch_sub_explicit(&heap->threads, 1, memory_order_relaxed);
  size_t i = (size_t)((char *)t->row[0] - stacks.base) / STACKS;
  atomic_fetch_and(&stacks.used[i / 64], ~(UINT64_C(1) << (i % 64)));
}

static void reserve_stacks(void) {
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

/* Register the calling thread. The process heap keeps its record in TLS; any
 * other heap's lives in the mapping of its recycled slots. Registering
 * may allocate (glibc grows its key table); that reenters through the record
 * set up here. */
static thread *attach(nalloc_heap *heap, thread *t) {
  if (!boot(heap)) {
    return NULL;
  }
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, reserve_stacks);
  void **rows = NULL;
  for (size_t w = 0; w < stacks.count / 64 && rows == NULL; ++w) {
    uint64_t bits = stacks.used[w]; /* claim the lowest clear bit */
    while (~bits != 0 && !atomic_compare_exchange_weak(&stacks.used[w], &bits,
                                                       bits | (bits + 1))) {
    }
    if (~bits != 0) {
      size_t i = w * 64 + (size_t)__builtin_ctzll(~bits);
      rows = (void **)(stacks.base + i * STACKS);
    }
  }
  if (rows == NULL) {
    return NULL;
  }
  t = t ? t : (thread *)(rows + SMALL * DEEP + (CLASSES - SMALL) * 64);
  *t = (thread){.heap = heap, .tick = 1, .live = true};
  for (unsigned c = 0; c < CLASSES; ++c) {
    t->row[c] = rows + (c < SMALL ? c * DEEP : SMALL * DEEP + (c - SMALL) * 64);
    t->room[c] = least_room(c);
  }
  atomic_fetch_add_explicit(&heap->threads, 1, memory_order_relaxed);
  pthread_setspecific(heap->key, t);
  last = heap == &process ? last : t;
  return t;
}

/* Open a span of class c with the given stride: sixteen slots, or one block,
 * whichever is larger. */
static __attribute__((noinline)) span *open_span(nalloc_heap *heap, thread *t,
                                                 unsigned c, uint32_t stride) {
  size_t n = ((size_t)stride * 16 + BLOCK - 1) >> SHIFT;
  n = n ? n : 1;
  /* A thread's first span of a class stays on small pages; one that needs
   * another has shown it fills them, and goes where huge pages are asked. */
  size_t i = pool_take(heap, n, 1, t->cur[c] != NULL);
  if (i == SIZE_MAX) {
    return NULL;
  }
  char *data = heap->base + (i << SHIFT);
  span *s = &heap->desc[i];
  *s = (span){.bump = data,
              .last = data + (n << SHIFT) - stride,
              .stride = stride,
              .blocks = (unsigned)n & 0xFFFFFFU,
              .cls = (uint8_t)c};
  atomic_init(&s->returned, 0);
  if (stride >= BIG) {
    size_t slots = (n << SHIFT) / stride;
    s->mask = slots == 64 ? UINT64_MAX : (UINT64_C(1) << slots) - 1;
  }
  atomic_init(&s->owner, t);
  for (size_t k = 0; k < n; ++k) {
    heap->route[i + k] = s;
  }
  ring_add(t, s);
  return s;
}

/* A run of blocks. With zero, its bytes are zeroed, but only blocks that were
 * ever written: blocks never used or given back are zero pages already. */
static void *large(nalloc_heap *heap, thread *t, size_t size, size_t align,
                   bool zero) {
  if (!t->live && !attach(heap, t)) {
    errno = ENOMEM;
    return NULL;
  }
  size_t n = (size >> SHIFT) + ((size & (BLOCK - 1)) != 0);
  span *keep = t->spare;
  if (keep != NULL && keep->blocks == n && align <= BLOCK) {
    t->spare = NULL;
    char *run = heap->base + ((size_t)(keep - heap->desc) << SHIFT);
    return zero ? memset(run, 0, size) : run;
  }
  bool fits = align <= heap->align && n <= 0xFFFFFF;
  size_t step = align > BLOCK ? align >> SHIFT : 1;
  size_t i = fits ? pool_take(heap, n, step, true) : SIZE_MAX;
  if (i == SIZE_MAX && fits) { /* the pool is full: give back what is idle */
    flush(heap, t, false);
    i = pool_take(heap, n, step, true);
  }
  if (i == SIZE_MAX) {
    errno = ENOMEM;
    return NULL;
  }
  span *s = &heap->desc[i];
  *s = (span){.blocks = (unsigned)n & 0xFFFFFFU, .cls = LARGE};
  heap->route[i] = s;
  char *run = heap->base + (i << SHIFT);
  for (size_t k = 0; zero && k < n; ++k) {
    if (heap->freed[i + k] != 0) {
      memset(run + (k << SHIFT), 0,
             size - (k << SHIFT) < BLOCK ? size - (k << SHIFT) : BLOCK);
    }
  }
  return run;
}

/* The recycled slots and current span had nothing: take returns, age the
 * spans, and find or open a span with room. Each event also visits one other
 * class: one whose span a free left empty, if any, whose recycled slots it
 * drains and, if that empties the current span too, the class was left
 * behind and its empty spans go to the pool at once, for other classes to
 * reuse while in cache; or else the next in turn, whose recycled slots it
 * halves, so an idle class lets its spans go. A class that comes back soon
 * after releasing at once keeps its spans from then on, until they idle out.
 * A class whose span would take more than an eighth of the heap takes runs. */
static __attribute__((noinline)) void *slow(nalloc_heap *heap, thread *t,
                                            unsigned c) {
  if (!t->live && !attach(heap, t)) {
    errno = ENOMEM;
    return NULL;
  }
  if ((size_t)stride_of(c) * 128 > heap->size) {
    return large(heap, t, stride_of(c), 1, false);
  }
  publish(t);
  ++t->tick;
  if (heap->orphans != NULL) {
    adopt(heap, t);
  }
  uint64_t gone = t->emptied & ~(t->keep | UINT64_C(1) << c);
  unsigned other = gone ? (unsigned)__builtin_ctzll(gone) : t->tick % CLASSES;
  t->emptied &= ~(UINT64_C(1) << other | UINT64_C(1) << c);
  drain(heap, t, other, gone ? 0 : t->n[other] / 2U);
  uint32_t least = least_room(other), half = t->room[other] / 2;
  trim(t, other, half > least ? half : least);
  t->room[other] = half > least ? half : least;
  if (other != c) {
    span *cur = t->cur[other];
    if (gone && cur && cur->used == 0) { /* left behind: it lets go at once */
      t->released[other] = t->tick;
      t->charge[other] = 0;
      for (span *s = cur->next; s != cur; s = s->next) {
        t->charge[other] += s->used == 0 ? s->blocks : 0;
      }
    }
    bool left = gone && cur && cur->used == 0;
    (void)visit(heap, t, other, 4, false, left ? 0 : IDLE);
  }
  span *s = visit(heap, t, c, 8, true, IDLE);
  if (s == NULL) {
    keep(heap, t, c);
    s = open_span(heap, t, c, stride_of(c));
  }
  if (s == NULL) {
    flush(heap, t, false); /* the pool is full: give back what is idle */
    s = open_span(heap, t, c, stride_of(c));
  }
  if (s == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  t->cur[c] = s;
  return take(heap, t, s);
}

static inline __attribute__((always_inline)) void *alloc(nalloc_heap *heap,
                                                         thread *t, size_t n) {
  unsigned c;
  if (n <= 1024) {
    c = small_class[(n + 15) >> 4];
  } else if (n <= MAX_FIXED) {
    c = class_of(n);
  } else {
    return large(heap, t, n, 1, false);
  }
  if (t->n[c] != 0) {
    return t->row[c][--t->n[c]];
  }
  t->dry |= UINT64_C(1) << c;
  span *s = t->cur[c];
  void *p = s ? take(heap, t, s) : NULL;
  return p ? p : slow(heap, t, c);
}

/* A free by a thread that does not own the span: post it to the span, or, for
 * a large run, keep it for the next request of its size or give it back. A
 * thread with a record gathers consecutive returns to one word of bits and
 * posts them with one atomic OR. */
static __attribute__((noinline)) void post(nalloc_heap *heap, thread *t,
                                           span *s, void *p) {
  if (s->cls == LARGE) {
    if (t != NULL && t->live && s->blocks <= CACHED_RUN && t->spare == NULL) {
      t->spare = s;
    } else {
      release(heap, s);
    }
    return;
  }
  size_t slot = slot_of(heap, s, p);
  _Atomic uint64_t *word =
      s->stride >= BIG ? &s->returned
                       : &heap->ret[(size_t)(s - heap->desc) * 64 + slot / 64];
  uint64_t bit = UINT64_C(1) << (slot % 64);
  if (t == NULL || !t->live) {
    atomic_fetch_or_explicit(word, bit, memory_order_release);
    return;
  }
  if (word != t->pend) {
    publish(t);
    t->pend = word;
  }
  t->pend_bits |= bit;
}

/* A free by the owner that overflows the class's recycled slots goes to the
 * span; if the slots ran out since they last grew, they deepen. Out of line: a
 * free that recycles saves no registers. */
static __attribute__((noinline)) void spill(nalloc_heap *heap, thread *t,
                                            span *s, void *p) {
  unsigned c = s->cls, n = t->n[c], most = c < SMALL ? DEEP : 64;
  if (t->dry >> c & 1) {
    t->dry &= ~(UINT64_C(1) << c);
    t->room[c] = 2 * n < most ? 2 * n : most;
  }
  give(heap, t, s, p);
}

/* t is the caller's record in the heap, or NULL if it has none. The address
 * check lets NULL and pointers of no heap fall through. */
static inline __attribute__((always_inline)) void
give_back(nalloc_heap *heap, thread *t, void *p) {
  uintptr_t off = (uintptr_t)p - (uintptr_t)heap->base;
  if (off >= heap->size) {
    return;
  }
  span *s = heap->route[off >> SHIFT];
  if (t != NULL && atomic_load_explicit(&s->owner, memory_order_relaxed) == t) {
    unsigned c = s->cls, n = t->n[c];
    if (n < t->room[c]) {
      t->row[c][n] = p;
      t->n[c] = n + 1;
      return;
    }
    spill(heap, t, s, p);
  } else {
    post(heap, t, s, p);
  }
}

/* The calling thread's record in a heap, if it has one. */
static thread *self(nalloc_heap *heap) {
  if (heap == &process) {
    return &here;
  }
  if (last == NULL || last->heap != heap) {
    thread *t = pthread_getspecific(heap->key);
    last = t != NULL ? t : last;
    return t;
  }
  return last;
}

/* ...or a fresh one. The process heap registers in its slow path. */
static thread *mine(nalloc_heap *heap) {
  thread *t = self(heap);
  t = t != NULL ? t : attach(heap, NULL);
  errno = t == NULL ? ENOMEM : errno;
  return t;
}

static inline nalloc_heap *pick(nalloc_heap *heap) {
  return heap != NULL ? heap : &process;
}

void *nalloc_heap_alloc(nalloc_heap *heap, size_t size) {
  if (heap == NULL) {
    return alloc(&process, &here, size);
  }
  thread *t = mine(heap);
  return t == NULL ? NULL : alloc(heap, t, size);
}

void nalloc_heap_free(nalloc_heap *heap, void *pointer) {
  if (heap == NULL) {
    give_back(&process, &here, pointer);
  } else {
    give_back(heap, self(heap), pointer);
  }
}

size_t nalloc_heap_usable_size(nalloc_heap *heap, const void *pointer) {
  heap = pick(heap);
  uintptr_t off = (uintptr_t)pointer - (uintptr_t)heap->base;
  if (off >= heap->size) {
    return 0;
  }
  span *s = heap->route[off >> SHIFT];
  return s->cls == LARGE ? (size_t)s->blocks << SHIFT : s->stride;
}

void *nalloc_heap_calloc(nalloc_heap *heap, size_t count, size_t size) {
  size_t bytes;
  if (__builtin_mul_overflow(count, size, &bytes)) {
    errno = ENOMEM;
    return NULL;
  }
  if (bytes > MAX_FIXED) {
    heap = pick(heap);
    thread *t = mine(heap);
    return t == NULL ? NULL : large(heap, t, bytes, 1, true);
  }
  void *p = nalloc_heap_alloc(heap, bytes);
  return p ? memset(p, 0, bytes) : NULL;
}

/* A large run grows in place when the blocks after it are free. */
static bool grow(nalloc_heap *heap, void *pointer, size_t size) {
  size_t i = ((uintptr_t)pointer - (uintptr_t)heap->base) >> SHIFT;
  span *s = heap->route[i];
  size_t n = (size >> SHIFT) + ((size & (BLOCK - 1)) != 0);
  if (s->cls != LARGE || i + n > heap->blocks || n > 0xFFFFFF ||
      !claim(heap, i + s->blocks, n - s->blocks)) {
    return false;
  }
  s->blocks = (unsigned)n & 0xFFFFFFU;
  return true;
}

/* Free a slot realloc moved out of. The owner gives one of 1 KiB and more to
 * its span rather than its recycled slots: its class was outgrown, and a span
 * it empties is released for other classes. */
static __attribute__((noinline)) void outgrown(nalloc_heap *heap, void *pointer,
                                               size_t have) {
  nalloc_heap *h = pick(heap);
  thread *t = heap == NULL ? &here : self(h);
  span *s = h->route[(size_t)((char *)pointer - h->base) >> SHIFT];
  if (have >= BIG && t != NULL && s->cls != LARGE &&
      atomic_load_explicit(&s->owner, memory_order_relaxed) == t) {
    give(h, t, s, pointer);
  } else {
    nalloc_heap_free(heap, pointer);
  }
}

void *nalloc_heap_realloc(nalloc_heap *heap, void *pointer, size_t size) {
  if (pointer == NULL) {
    return nalloc_heap_alloc(heap, size);
  }
  if (size == 0) {
    nalloc_heap_free(heap, pointer);
    return NULL;
  }
  size_t have = nalloc_heap_usable_size(heap, pointer);
  if (size <= have || grow(pick(heap), pointer, size)) {
    return pointer;
  }
  void *moved = nalloc_heap_alloc(heap, size);
  if (moved) {
    memcpy(moved, pointer, have);
    outgrown(heap, pointer, have);
  }
  return moved;
}

/* A slot of big class c aligned to align beyond 64 bytes: the newest recycled
 * slot if it is, else one from a span whose stride is the class size, a
 * multiple of the alignment, rather than the padded one. */
static __attribute__((noinline)) void *plain(nalloc_heap *heap, thread *t,
                                             unsigned c, size_t align) {
  if (!t->live && !attach(heap, t)) {
    errno = ENOMEM;
    return NULL;
  }
  uint32_t n = t->n[c];
  if (n != 0 && ((uintptr_t)t->row[c][n - 1] & (align - 1)) == 0) {
    t->n[c] = n - 1;
    return t->row[c][n - 1];
  }
  span *s = t->plain[c];
  void *p = s ? take(heap, t, s) : NULL;
  if (p == NULL && s != NULL) {
    collect(heap, s);
    p = take(heap, t, s);
  }
  if (p == NULL) {
    if ((s = open_span(heap, t, c, size_of(c))) == NULL) {
      errno = ENOMEM;
      return NULL;
    }
    t->plain[c] = s;
    t->cur[c] = t->cur[c] ? t->cur[c] : s; /* in the ring the thread flushes */
    p = take(heap, t, s);
  }
  return p;
}

/* Fixed classes serve alignments up to a block by rounding the size up to a
 * multiple: every class size at least the alignment is then a multiple of it,
 * and spans start on a block. Big classes' padded strides keep only 64. */
void *nalloc_heap_aligned_alloc(nalloc_heap *heap, size_t alignment,
                                size_t size) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    errno = EINVAL;
    return NULL;
  }
  size = size ? size : 1;
  if (alignment <= 16) {
    return nalloc_heap_alloc(heap, size);
  }
  if (size <= MAX_FIXED && alignment <= BLOCK) {
    size_t rounded = (size + alignment - 1) & ~(alignment - 1);
    unsigned c =
        rounded <= 1024 ? small_class[(rounded + 15) >> 4] : class_of(rounded);
    if (rounded > MAX_FIXED || alignment <= 64 || size_of(c) < BIG) {
      return nalloc_heap_alloc(heap, rounded);
    }
    heap = pick(heap);
    thread *t = mine(heap);
    return t == NULL ? NULL : plain(heap, t, c, alignment);
  }
  heap = pick(heap);
  thread *t = mine(heap);
  return t == NULL ? NULL : large(heap, t, size, alignment, false);
}

void nalloc_heap_collect(nalloc_heap *heap) {
  heap = pick(heap);
  thread *t = self(heap);
  if (t != NULL && t->live) {
    flush(heap, t, false);
    adopt(heap, t);
  }
}

void nalloc_heap_retain(nalloc_heap *heap, size_t milliseconds) {
  heap = pick(heap);
  nalloc_heap_collect(heap);
  heap->delay = milliseconds < UINT32_MAX ? (uint32_t)milliseconds : UINT32_MAX;
  purge(heap, now_ms());
}

bool nalloc_heap_detach(nalloc_heap *heap) {
  heap = pick(heap);
  thread *t = self(heap);
  if (t != NULL && t->live) {
    pthread_setspecific(heap->key, NULL);
    thread_exit(t);
  }
  return true;
}

/* A failed map sets ENOMEM. */
nalloc_heap *nalloc_heap_create(size_t size) {
  nalloc_heap *heap = mmap(NULL, sizeof *heap, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (heap == MAP_FAILED) {
    return NULL;
  }
  heap->delay = DELAY;
  if (!reserve(heap, size, (size_t)1 << HEAP_SHIFT)) {
    munmap(heap, sizeof *heap);
    return NULL;
  }
  return heap;
}

bool nalloc_heap_destroy(nalloc_heap *heap) {
  if (atomic_load_explicit(&heap->threads, memory_order_relaxed) != 0) {
    errno = EBUSY;
    return false;
  }
  pthread_key_delete(heap->key);
  munmap(heap->map, heap->length);
  munmap(heap, sizeof *heap);
  return true;
}
