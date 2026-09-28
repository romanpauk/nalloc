#include "class.h"

#include <errno.h>
#include <string.h>

/* This thread's state in the process heap. Until it registers, every class's
 * recycled slots are empty: they end at a word that reads NULL. */
static void *none[1];
#define NONE                                                                   \
  none + 1, none + 1, none + 1, none + 1, none + 1, none + 1, none + 1
_Static_assert(CLASSES == 7 * 8, "one NONE per class");
static _Thread_local thread here = {
    .top = {NONE, NONE, NONE, NONE, NONE, NONE, NONE, NONE}};
static _Thread_local thread *last; /* ...and in the last other heap it used. */

/* Name span s's owner and class in the tag of each of its blocks, which a free
 * reads to find both with one load. */
static void heap_tag(nalloc_heap *heap, span *s, thread *owner) {
  size_t i = (size_t)(s - heap->desc);
  uint64_t tag = (uintptr_t)owner + s->cls;
  for (size_t k = 0; k < s->blocks; ++k) {
    atomic_store_explicit(&heap->tag[i + k], tag, memory_order_relaxed);
  }
}

/* After fork only the calling thread exists in the child, so nothing is in
 * flight and what the others held can be reclaimed: the bitmap is rebuilt from
 * the spans and runs that exist, and the spans of the other threads are
 * abandoned for the caller to adopt. */
void heap_fork(void) {
  nalloc_heap *heap = &process;
  memset((void *)heap->bits, 0, (heap->top + 63) / 64 * sizeof(uint64_t));
  heap->orphans = NULL; /* rebuilt below, spans abandoned before included */
  for (size_t i = 0; i < heap->top; ++i) {
    span *s = heap->route[i];
    if (s != &heap->desc[i]) {
      continue;
    }
    pool_claim(heap, i, s->blocks);
    i += s->blocks - 1;
    if (s->cls != LARGE && s->owner != &here) {
      s->owner = NULL;
      heap_tag(heap, s, NULL);
      s->next = heap->orphans;
      heap->orphans = s;
    }
  }
  heap->hint[0] = 0;
  heap->hint[1] = heap->split;
}

static void heap_release(nalloc_heap *heap, span *s) {
  size_t i = (size_t)(s - heap->desc);
  for (uint64_t m = s->stride < BIG ? s->mask : 0; m != 0; m &= m - 1) {
    heap->loc[i * 64 + (size_t)__builtin_ctzll(m)] = 0; /* clean for reuse */
  }
  heap->route[i] = NULL; /* the rest name s until reused, but are never read */
  atomic_store_explicit(&heap->tag[i], 0, memory_order_relaxed);
  pool_give(heap, i, s->blocks);
}

static inline bool heap_space(const span *s) {
  return s->mask || (s->stride < BIG && s->bump <= s->last);
}

/* Move the freed slots of one word of a small span, as many as the thread's
 * recycled row of the class takes, onto that row, and return one of them. */
static __attribute__((noinline, returns_nonnull)) void *
heap_take_freed(nalloc_heap *heap, thread *t, span *s, uint64_t m) {
  unsigned c = s->cls;
  size_t block = (size_t)(s - heap->desc), w = (size_t)__builtin_ctzll(m);
  uint64_t *word = &heap->loc[block * 64 + w], bits = *word;
  char *data = heap->base + (block << SHIFT) + w * 64 * s->stride;
  void **first = t->top[c], **q = first;
  do {
    *q++ = data + (size_t)__builtin_ctzll(bits) * s->stride;
    bits &= bits - 1;
  } while (bits != 0 && q < t->end[c]);
  *word = bits;
  s->mask = bits != 0 ? m : m & (m - 1);
  s->used += (uint32_t)(q - first);
  t->top[c] = q - 1;
  return q[-1];
}

/* A free slot of the span, a freed one before a fresh one; NULL if none. */
static inline void *heap_take(nalloc_heap *heap, thread *t, span *s) {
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
    return heap_take_freed(heap, t, s, m);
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
static void heap_reclaim(nalloc_heap *heap, span *s) {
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

/* The slot number of p in its span: small spans are one block, and big ones
 * start at their bump pointer. */
static inline size_t heap_slot(const nalloc_heap *heap, const span *s,
                               const void *p) {
  if (s->stride < BIG) {
    uint64_t off = (uintptr_t)p - (uintptr_t)heap->base & (BLOCK - 1);
    return (off * class_inverse[s->cls]) >> 32;
  }
  return (uint32_t)((const char *)p - s->bump) / s->stride;
}

/* Return a slot to its span; the caller owns the span. A span left empty
 * names its class for the next slow path to release. */
static inline void heap_give(nalloc_heap *heap, thread *t, span *s, void *p) {
  size_t slot = heap_slot(heap, s, p);
  if (s->stride < BIG) { /* a bit of the block's words, and one for the word */
    heap->loc[(size_t)(s - heap->desc) * 64 + slot / 64] |= UINT64_C(1)
                                                            << (slot % 64);
    slot /= 64;
  }
  s->mask |= UINT64_C(1) << slot;
  if (--s->used == 0) {
    t->emptied |= UINT64_C(1) << s->cls;
  }
}

static void heap_ring_add(thread *t, span *s) {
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
static void heap_unkeep(nalloc_heap *heap, thread *t, unsigned c) {
  if (t->keep >> c & 1) {
    atomic_fetch_sub_explicit(&heap->kept, t->charge[c], memory_order_relaxed);
    t->keep &= ~(UINT64_C(1) << c);
  }
}

/* A class that opens a span soon after releasing its spans at once keeps them
 * from now on, if the heap's budget for kept blocks has room for what it let
 * go of. */
static void heap_keep(nalloc_heap *heap, thread *t, unsigned c) {
  if (t->released[c] != 0 && t->tick - t->released[c] < REUSE &&
      (t->keep >> c & 1) == 0 && heap->kept + t->charge[c] <= KEPT) {
    atomic_fetch_add_explicit(&heap->kept, t->charge[c], memory_order_relaxed);
    t->keep |= UINT64_C(1) << c;
  }
}

static span *heap_visit(nalloc_heap *heap, thread *t, unsigned c,
                        unsigned budget, bool want, uint32_t idle) {
  span *cur = t->cur[c], *prev = cur, *s = cur;
  while (s != NULL && budget-- != 0) {
    heap_reclaim(heap, s);
    if (s != cur) {
      s->stamp = s->used != 0 ? 0 : s->stamp != 0 ? s->stamp : t->tick;
    }
    if (s != cur && s != t->plain[c] && s->used == 0 &&
        t->tick - s->stamp >= idle) {
      prev->next = s->next;
      heap_release(heap, s);
      heap_unkeep(heap, t, c); /* idled out: it did not come back */
      s = prev->next;
    } else {
      if (want && heap_space(s)) {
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

static void heap_post(nalloc_heap *heap, thread *t, void *p, unsigned c,
                      bool adopt);

/* Give a class's recycled slots back to their spans, keeping the oldest; one
 * of another thread's spans is posted to it. */
static void heap_drain(nalloc_heap *heap, thread *t, unsigned c,
                       unsigned keep) {
  while (t->top[c] > t->row[c] + keep) {
    void *p = *--t->top[c];
    span *s = heap->route[(size_t)((char *)p - heap->base) >> SHIFT];
    if (atomic_load_explicit(&s->owner, memory_order_relaxed) == t) {
      heap_give(heap, t, s, p);
    } else {
      heap_post(heap, t, p, s->cls, false);
    }
  }
}

/* Post the returns the thread has gathered for one word of another's span. */
static void heap_publish(thread *t) {
  if (t->pend != NULL) {
    atomic_fetch_or_explicit(t->pend, t->pend_bits, memory_order_release);
    t->pend = NULL;
    t->pend_bits = 0;
  }
}

/* Return the thread's recycled slots, kept run and empty spans; on exit,
 * abandon the rest for another thread of the heap to adopt. */
static void heap_flush(nalloc_heap *heap, thread *t, bool exiting) {
  heap_publish(t);
  if (t->spare) {
    heap_release(heap, t->spare);
    t->spare = NULL;
  }
  for (unsigned c = 0; c < CLASSES; ++c) {
    heap_unkeep(heap, t, c);
    heap_drain(heap, t, c, 0);
    span *start = t->cur[c], *s = start;
    t->cur[c] = NULL;
    t->plain[c] = NULL;
    while (s != NULL) {
      span *next = s->next;
      heap_reclaim(heap, s);
      if (s->used == 0) {
        heap_release(heap, s);
      } else if (exiting) {
        atomic_store_explicit(&s->owner, NULL, memory_order_release);
        heap_tag(heap, s, NULL);
        s->next = heap->orphans;
        while (!atomic_compare_exchange_weak(&heap->orphans, &s->next, s)) {
        }
      } else {
        heap_ring_add(t, s);
        t->cur[c] = s;
      }
      s = next == start ? NULL : next;
    }
  }
  heap_publish(t); /* what draining posted */
}

/* Take over an abandoned span of class c that has room after its returns are
 * collected and return it, or take every one for CLASSES; the rest stay
 * abandoned. A thread that took full spans, or spans of classes it does not
 * use, would hold them, and the returns to them, without visiting. */
static span *heap_adopt(nalloc_heap *heap, thread *t, unsigned c) {
  span *s = atomic_exchange(&heap->orphans, NULL), *left = NULL, *last = NULL;
  span *taken = NULL;
  for (span *next; s != NULL; s = next) {
    next = s->next;
    if (c == CLASSES || (!taken && s->cls == c)) {
      heap_reclaim(heap, s);
      if (s->used == 0) {
        heap_release(heap, s);
        continue;
      }
      if (c == CLASSES || heap_space(s)) {
        atomic_store_explicit(&s->owner, t, memory_order_relaxed);
        heap_tag(heap, s, t);
        s->stamp = 0;
        heap_ring_add(t, s);
        t->cur[s->cls] = s;
        taken = s;
        continue;
      }
    }
    s->next = left;
    left = s;
    last = last ? last : s;
  }
  if (left != NULL) {
    last->next = heap->orphans;
    while (!atomic_compare_exchange_weak(&heap->orphans, &last->next, left)) {
    }
  }
  return taken;
}

/* Runs at thread exit, and on detach, on the exiting thread. The record may be
 * in the thread's stack slot, so the slot goes last. */
void heap_exit(void *argument) {
  thread *t = argument;
  nalloc_heap *heap = t->heap;
  heap_flush(heap, t, true);
  t->live = false;
  last = last == t ? NULL : last;
  atomic_fetch_sub_explicit(&heap->threads, 1, memory_order_relaxed);
  stack_release(t);
}

/* Register the calling thread. The process heap keeps its record in TLS; any
 * other heap's lives in the mapping of its recycled slots. Registering
 * may allocate (glibc grows its key table); that reenters through the record
 * set up here. */
static thread *heap_attach(nalloc_heap *heap, thread *t) {
  void **rows = region_boot(heap) ? stack_claim() : NULL;
  if (rows == NULL) {
    return NULL;
  }
  size_t big = SMALL * (512 + DEEP); /* below 1 KiB, a page ends in the NULL */
  t = t ? t : (thread *)(rows + big + ((CLASSES - SMALL) * 65 + 7) / 8 * 8);
  *t = (thread){.heap = heap, .tick = 1, .live = true};
  for (unsigned c = 0; c < CLASSES; ++c) {
    t->row[c] = rows + (c < SMALL ? c * (512 + DEEP) + 512
                                  : big + (c - SMALL) * 65 + 1);
    t->top[c] = t->row[c];
    t->end[c] = t->row[c] + class_room(c);
  }
  atomic_fetch_add_explicit(&heap->threads, 1, memory_order_relaxed);
  pthread_setspecific(heap->key, t);
  last = heap == &process ? last : t;
  return t;
}

/* Open a span of class c with the given stride: sixteen slots, or one block,
 * whichever is larger. */
static __attribute__((noinline)) span *heap_open(nalloc_heap *heap, thread *t,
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
  heap_tag(heap, s, t);
  heap_ring_add(t, s);
  return s;
}

/* A run of blocks. With zero, its bytes are zeroed, but only blocks that were
 * ever written: blocks never used or given back are zero pages already. */
static void *heap_large(nalloc_heap *heap, thread *t, size_t size, size_t align,
                        bool zero) {
  if (!t->live && !heap_attach(heap, t)) {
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
    heap_flush(heap, t, false);
    i = pool_take(heap, n, step, true);
  }
  if (i == SIZE_MAX) {
    errno = ENOMEM;
    return NULL;
  }
  span *s = &heap->desc[i];
  *s = (span){.blocks = (unsigned)n & 0xFFFFFFU, .cls = LARGE};
  heap->route[i] = s;
  atomic_store_explicit(&heap->tag[i], LARGE, memory_order_relaxed);
  char *run = heap->base + (i << SHIFT);
  for (size_t k = 0; zero && k < n; ++k) {
    if (heap->freed[i + k] != 0) {
      memset(run + (k << SHIFT), 0,
             size - (k << SHIFT) < BLOCK ? size - (k << SHIFT) : BLOCK);
    }
  }
  return run;
}

/* Visit class c's spans for the slow path of another. A class a free left
 * behind, whose current span is empty, lets go of its empty spans at once, and
 * of the current one too once it is the last. */
static void heap_tend(nalloc_heap *heap, thread *t, unsigned c, bool gone) {
  span *cur = t->cur[c];
  bool left = gone && cur && cur->used == 0;
  if (left) {
    t->released[c] = t->tick;
    t->charge[c] = 0;
    for (span *s = cur->next; s != cur; s = s->next) {
      t->charge[c] += s->used == 0 ? s->blocks : 0;
    }
  }
  (void)heap_visit(heap, t, c, 4, false, left ? 0 : IDLE);
  if (left && cur->next == cur && t->plain[c] != cur) {
    heap_release(heap, cur);
    t->cur[c] = NULL;
  }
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
static __attribute__((noinline)) void *heap_slow(nalloc_heap *heap, thread *t,
                                                 unsigned c) {
  if (!t->live && !heap_attach(heap, t)) {
    errno = ENOMEM;
    return NULL;
  }
  if ((size_t)class_stride(c) * 128 > heap->size) {
    return heap_large(heap, t, class_stride(c), 1, false);
  }
  heap_publish(t);
  ++t->tick;
  uint64_t gone = t->emptied & ~(t->keep | UINT64_C(1) << c);
  unsigned other = gone ? (unsigned)__builtin_ctzll(gone) : t->tick % CLASSES;
  t->emptied &= ~(UINT64_C(1) << other | UINT64_C(1) << c);
  heap_drain(heap, t, other,
             gone ? 0 : (unsigned)(t->top[other] - t->row[other]) / 2U);
  uint32_t least = class_room(other);
  uint32_t half = (uint32_t)(t->end[other] - t->row[other]) / 2;
  stack_trim(t, other, half > least ? half : least);
  t->end[other] = t->row[other] + (half > least ? half : least);
  if (other != c) {
    heap_tend(heap, t, other, gone);
  }
  span *s = heap_visit(heap, t, c, 8, true, IDLE);
  if (s == NULL && heap->orphans != NULL) {
    s = heap_adopt(heap, t, c);
  }
  if (s == NULL) {
    heap_keep(heap, t, c);
    s = heap_open(heap, t, c, class_stride(c));
  }
  if (s == NULL) {
    heap_flush(heap, t, false); /* the pool is full: give back what is idle */
    s = heap_open(heap, t, c, class_stride(c));
  }
  if (s == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  t->cur[c] = s;
  return heap_take(heap, t, s);
}

static inline __attribute__((always_inline)) void *
heap_serve(nalloc_heap *heap, thread *t, size_t n) {
  unsigned c;
  if (n <= 1024) {
    c = class_small[(n + 15) >> 4];
  } else if (n <= MAX_FIXED) {
    c = class_of(n);
  } else {
    return heap_large(heap, t, n, 1, false);
  }
  void **q = t->top[c];
  if (q[-1] != NULL) {
    t->top[c] = q - 1;
    return q[-1];
  }
  t->dry |= UINT64_C(1) << c;
  span *s = t->cur[c];
  void *p = s ? heap_take(heap, t, s) : NULL;
  return p ? p : heap_slow(heap, t, c);
}

/* Full recycled slots deepen if they ran out since they last grew. */
static void heap_deepen(thread *t, unsigned c) {
  unsigned most = c < SMALL ? DEEP : 64;
  unsigned n = (unsigned)(t->top[c] - t->row[c]);
  if (__builtin_expect(t->dry >> c & 1, 0)) {
    t->dry &= ~(UINT64_C(1) << c);
    t->end[c] = t->row[c] + (2 * n < most ? 2 * n : most);
  }
}

/* A free by a thread that does not own the span: post it to the span, or, for
 * a large run, keep it for the next request of its size or give it back. A
 * thread with a record gathers consecutive returns to one word of bits and
 * posts them with one atomic OR. One that frees a stream of other threads'
 * slots of a class, a row of them with none of its own in between, adopts
 * them: they go on its recycled slots, still in use in their spans. */
static __attribute__((noinline)) void
heap_post(nalloc_heap *heap, thread *t, void *p, unsigned c, bool adopt) {
  if (adopt && c < SMALL && t != NULL && t->live) {
    void **q = t->top[c];
    t->foreign[c] = q > t->mark[c] ? 0 : t->foreign[c] + 1;
    if (t->foreign[c] > 64 && q == t->end[c]) {
      heap_deepen(t, c);
    }
    bool room = t->foreign[c] > 64 && q < t->end[c];
    if (room) {
      *q++ = p;
      t->top[c] = q;
    }
    t->mark[c] = q;
    if (room) {
      return;
    }
  }
  span *s = heap->route[(size_t)((char *)p - heap->base) >> SHIFT];
  if (c == LARGE) {
    if (t != NULL && t->live && s->blocks <= CACHED_RUN && t->spare == NULL) {
      t->spare = s;
    } else {
      heap_release(heap, s);
    }
    return;
  }
  size_t slot = heap_slot(heap, s, p);
  _Atomic uint64_t *word =
      s->stride >= BIG ? &s->returned
                       : &heap->ret[(size_t)(s - heap->desc) * 64 + slot / 64];
  uint64_t bit = UINT64_C(1) << (slot % 64);
  if (t == NULL || !t->live) {
    atomic_fetch_or_explicit(word, bit, memory_order_release);
    return;
  }
  if (word != t->pend) {
    heap_publish(t);
    t->pend = word;
  }
  t->pend_bits |= bit;
}

/* A free by the owner that overflows the class's recycled slots goes to the
 * span; if the slots ran out since they last grew, they deepen. Out of line: a
 * free that recycles saves no registers. */
static __attribute__((noinline)) void heap_spill(nalloc_heap *heap, thread *t,
                                                 void *p) {
  span *s = heap->route[(size_t)((char *)p - heap->base) >> SHIFT];
  heap_deepen(t, s->cls);
  heap_give(heap, t, s, p);
}

/* t is the caller's record in the heap, or NULL if it has none. The address
 * check lets NULL and pointers of no heap fall through. */
static inline __attribute__((always_inline)) void
heap_give_back(nalloc_heap *heap, thread *t, void *p) {
  uintptr_t off = (uintptr_t)p - (uintptr_t)heap->base;
  if (off >= heap->size) {
    return;
  }
  uint64_t c = /* the class if t owns the span; records are aligned to 64 */
      atomic_load_explicit(&heap->tag[off >> SHIFT], memory_order_relaxed) -
      (uintptr_t)t;
  if (__builtin_expect(t != NULL && c < 64, 1)) {
    void **q = t->top[c];
    if (q < t->end[c]) {
      *q = p;
      t->top[c] = q + 1;
      return;
    }
    heap_spill(heap, t, p);
  } else {
    heap_post(heap, t, p, (unsigned)(c % 64), true);
  }
}

/* The calling thread's record in a heap, if it has one. */
static thread *heap_self(nalloc_heap *heap) {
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
static thread *heap_mine(nalloc_heap *heap) {
  thread *t = heap_self(heap);
  t = t != NULL ? t : heap_attach(heap, NULL);
  errno = t == NULL ? ENOMEM : errno;
  return t;
}

/* The record reached through one address: the compiler would otherwise add the
 * thread pointer to a reloaded offset for every field. */
static inline thread *heap_here(void) {
  thread *t = &here;
  __asm__("" : "+r"(t));
  if (t == NULL) {
    __builtin_unreachable();
  }
  return t;
}

static inline nalloc_heap *heap_pick(nalloc_heap *heap) {
  return heap != NULL ? heap : &process;
}

void *heap_alloc(nalloc_heap *heap, size_t size) {
  if (heap == NULL) {
    return heap_serve(&process, heap_here(), size);
  }
  thread *t = heap_mine(heap);
  return t == NULL ? NULL : heap_serve(heap, t, size);
}

void heap_free(nalloc_heap *heap, void *pointer) {
  if (heap == NULL) {
    heap_give_back(&process, heap_here(), pointer);
  } else {
    heap_give_back(heap, heap_self(heap), pointer);
  }
}

size_t heap_usable_size(nalloc_heap *heap, const void *pointer) {
  heap = heap_pick(heap);
  uintptr_t off = (uintptr_t)pointer - (uintptr_t)heap->base;
  if (off >= heap->size) {
    return 0;
  }
  span *s = heap->route[off >> SHIFT];
  return s->cls == LARGE ? (size_t)s->blocks << SHIFT : s->stride;
}

void *heap_calloc(nalloc_heap *heap, size_t count, size_t size) {
  size_t bytes;
  if (__builtin_mul_overflow(count, size, &bytes)) {
    errno = ENOMEM;
    return NULL;
  }
  if (bytes > MAX_FIXED) {
    heap = heap_pick(heap);
    thread *t = heap_mine(heap);
    return t == NULL ? NULL : heap_large(heap, t, bytes, 1, true);
  }
  void *p = heap_alloc(heap, bytes);
  return p ? memset(p, 0, bytes) : NULL;
}

/* A large run grows in place when the blocks after it are free. */
static bool heap_grow(nalloc_heap *heap, span *s, size_t size) {
  size_t i = (size_t)(s - heap->desc);
  size_t n = (size >> SHIFT) + ((size & (BLOCK - 1)) != 0);
  if (s->cls != LARGE || i + n > heap->blocks || n > 0xFFFFFF ||
      !pool_claim(heap, i + s->blocks, n - s->blocks)) {
    return false;
  }
  s->blocks = (unsigned)n & 0xFFFFFFU;
  return true;
}

/* Free a slot realloc moved out of. The owner gives one of 1 KiB and more to
 * its span rather than its recycled slots: its class was outgrown, and a span
 * it empties is released for other classes. */
static __attribute__((noinline)) void
heap_outgrown(nalloc_heap *heap, span *s, void *pointer, size_t have) {
  nalloc_heap *h = heap_pick(heap);
  thread *t = heap == NULL ? &here : heap_self(h);
  if (have >= BIG && t != NULL && s->cls != LARGE &&
      atomic_load_explicit(&s->owner, memory_order_relaxed) == t) {
    heap_give(h, t, s, pointer);
  } else {
    heap_free(heap, pointer);
  }
}

void *heap_realloc(nalloc_heap *heap, void *pointer, size_t size) {
  if (pointer == NULL) {
    return heap_alloc(heap, size);
  }
  if (size == 0) {
    heap_free(heap, pointer);
    return NULL;
  }
  nalloc_heap *h = heap_pick(heap);
  span *s = h->route[((uintptr_t)pointer - (uintptr_t)h->base) >> SHIFT];
  size_t have = s->cls == LARGE ? (size_t)s->blocks << SHIFT : s->stride;
  if (size <= have || heap_grow(h, s, size)) {
    return pointer;
  }
  void *moved = heap_alloc(heap, size);
  if (moved) {
    memcpy(moved, pointer, have);
    heap_outgrown(heap, s, pointer, have);
  }
  return moved;
}

/* A slot of big class c aligned to align beyond 64 bytes: the newest recycled
 * slot if it is, else one from a span whose stride is the class size, a
 * multiple of the alignment, rather than the padded one. */
static __attribute__((noinline)) void *heap_plain(nalloc_heap *heap, thread *t,
                                                  unsigned c, size_t align) {
  if (!t->live && !heap_attach(heap, t)) {
    errno = ENOMEM;
    return NULL;
  }
  void **q = t->top[c];
  if (q[-1] != NULL && ((uintptr_t)q[-1] & (align - 1)) == 0) {
    t->top[c] = q - 1;
    return q[-1];
  }
  span *s = t->plain[c];
  void *p = s ? heap_take(heap, t, s) : NULL;
  if (p == NULL && s != NULL) {
    heap_reclaim(heap, s);
    p = heap_take(heap, t, s);
  }
  if (p == NULL) {
    if ((s = heap_open(heap, t, c, class_size(c))) == NULL) {
      errno = ENOMEM;
      return NULL;
    }
    t->plain[c] = s;
    t->cur[c] = t->cur[c] ? t->cur[c] : s; /* in the ring the thread flushes */
    p = heap_take(heap, t, s);
  }
  return p;
}

/* Fixed classes serve alignments up to a block by rounding the size up to a
 * multiple: every class size at least the alignment is then a multiple of it,
 * and spans start on a block. Big classes' padded strides keep only 64. */
void *heap_aligned_alloc(nalloc_heap *heap, size_t alignment, size_t size) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    errno = EINVAL;
    return NULL;
  }
  size = size ? size : 1;
  if (alignment <= 16) {
    return heap_alloc(heap, size);
  }
  if (size <= MAX_FIXED && alignment <= BLOCK) {
    size_t rounded = (size + alignment - 1) & ~(alignment - 1);
    if (rounded > MAX_FIXED || alignment <= 64) { /* padding is 64 bytes */
      return heap_alloc(heap, rounded);
    }
    unsigned c =
        rounded <= 1024 ? class_small[(rounded + 15) >> 4] : class_of(rounded);
    if (class_size(c) < BIG) {
      return heap_alloc(heap, rounded);
    }
    heap = heap_pick(heap);
    thread *t = heap_mine(heap);
    return t == NULL ? NULL : heap_plain(heap, t, c, alignment);
  }
  heap = heap_pick(heap);
  thread *t = heap_mine(heap);
  return t == NULL ? NULL : heap_large(heap, t, size, alignment, false);
}

void heap_collect(nalloc_heap *heap) {
  heap = heap_pick(heap);
  thread *t = heap_self(heap);
  if (t != NULL && t->live) {
    heap_flush(heap, t, false);
    heap_adopt(heap, t, CLASSES);
  }
}

void heap_retain(nalloc_heap *heap, size_t milliseconds) {
  heap = heap_pick(heap);
  heap_collect(heap);
  heap->delay = milliseconds < UINT32_MAX ? (uint32_t)milliseconds : UINT32_MAX;
  pool_purge(heap, pool_now());
}

bool heap_detach(nalloc_heap *heap) {
  heap = heap_pick(heap);
  thread *t = heap_self(heap);
  if (t != NULL && t->live) {
    pthread_setspecific(heap->key, NULL);
    heap_exit(t);
  }
  return true;
}
