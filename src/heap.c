//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "class.h"

#include <errno.h>
#include <string.h>

/* The record of a thread not registered with the process heap: every class's
 * recycled slots are empty, they end at a word that reads NULL, and it is not
 * live, so the first allocation registers. Nothing writes it; a thread that
 * registers starts from a copy. */
static void *none[1];
#define NONE                                                                   \
  none + 1, none + 1, none + 1, none + 1, none + 1, none + 1, none + 1
_Static_assert(CLASSES == 7 * 8, "one NONE per class");
static thread idle = {.top = {NONE, NONE, NONE, NONE, NONE, NONE, NONE, NONE}};
/* This thread's record in the process heap, in its slot once it registers; TLS
 * holds only the pointer, so a thread that never allocates touches no more. */
static _Thread_local thread *here = &idle;
static _Thread_local thread *last; /* ...and in the last other heap it used. */

/* Name span s's owner and class in the tag of each of its blocks, which a free
 * reads to find both with one load. */
static void heap_tag(nalloc_heap *heap, span *s, thread *owner) {
  size_t i = (size_t)(s - heap->desc);
  uint64_t tag = (uintptr_t)owner + s->cls + (s->ext ? 64U : 0U);
  for (size_t k = 0; k < s->blocks; ++k) {
    atomic_store_explicit(&heap->tag[i + k], tag, memory_order_relaxed);
  }
}

static inline grp *heap_g(const nalloc_heap *heap, uint32_t id) {
  return &heap->grps[id - 1];
}

#if HAS_FORK
/* After fork only the calling thread exists in the child, and the others may
 * have been stopped anywhere. What they held is reclaimed: the bitmap is
 * rebuilt from the spans and runs that exist, their spans are abandoned for the
 * caller to adopt, and what they had posted is found again. The queues move to
 * the ret words, without the places that were reserved and never filled, and
 * the spans and the caller's groups are told of every ret word that has bits.
 */
static __attribute__((cold)) void heap_fork(void) {
  nalloc_heap *heap = &process;
  memset((void *)heap->bits, 0, (heap->top + 63) / 64 * sizeof(uint64_t));
  memset((void *)heap->orphans, 0, sizeof heap->orphans); /* rebuilt below */
  for (uint32_t id = 1; id <= heap->gtop && id <= heap->gmax; ++id) {
    grp *q = heap_g(heap, id);
    for (size_t k = 0; k < MAIL; ++k) {
      if (q->cell[k].bits != 0) {
        heap->ret[q->cell[k].loc] |= q->cell[k].bits;
        q->cell[k].bits = 0;
      }
    }
    if ((q->tail & MAIL_OPEN) != 0) {
      q->tail = MAIL_OPEN | q->head;
    }
  }
  for (size_t i = 0; i < heap->top; ++i) {
    span *s = heap->route[i];
    if (s != &heap->desc[i]) {
      continue;
    }
    pool_claim(heap, i, s->blocks);
    const _Atomic uint64_t *ret = &heap->ret[i * 64];
    i += s->blocks - 1;
    if (s->cls == LARGE) {
      continue;
    }
    for (size_t w = 0; w * 64 < s->slots; ++w) {
      if (ret[w] != 0) {
        s->returned |= UINT64_C(1) << w;
      }
    }
    if (s->owner != here) {
      s->owner = NULL;
      heap_tag(heap, s, NULL);
      s->next = heap->orphans[s->cls];
      heap->orphans[s->cls] = s;
    } else if (s->returned != 0) {
      heap_g(heap, s->sid >> 6)->rpend |= UINT64_C(1) << (s->sid & 63);
    }
  }
  heap->hint[0] = 0;
  heap->hint[1] = heap->split;
}

/* Registered after the first record: FreeBSD's pthread_atfork allocates. */
static void heap_forks(void) { thread_atfork(heap_fork); }
#endif

static void heap_release(nalloc_heap *heap, span *s) {
  size_t i = (size_t)(s - heap->desc);
  for (uint64_t m = s->mask; m != 0; m &= m - 1) {
    heap->loc[i * 64 + (size_t)__builtin_ctzll(m)] = 0; /* clean for reuse */
  }
  atomic_store_explicit(&heap->tag[i], 0, memory_order_relaxed);
  pool_give(heap, i, s->blocks);
}

/* The levels, top to bottom. The heap holds blocks, taken and given back in
 * runs by pool.c: a large allocation is a run. A thread holds spans, in groups
 * by class, and a span words of freed slots, a word one bit per slot. Each
 * level has a mask of the children with something free, and the thread takes
 * and gives back whole words; a row of recycled slots on top serves the slot
 * just freed. Other threads give back into the ret words, and a word that was
 * empty tells its span, and a span its group, with one atomic OR each. */

/* A class's row begins as ROW words in its lane, after the record and the
 * lanes of the classes before it, so that a thread that uses a few classes
 * touches a few pages. A class below BIG that deepens past ROW moves to its own
 * DEEPEST words. */
static inline lane *heap_lane(const thread *t, unsigned c) {
  return (lane *)(t + 1) + c;
}

static inline void **heap_front(const thread *t, unsigned c) {
  return heap_lane(t, c)->row + 1;
}

static inline void **heap_deep(const thread *t, unsigned c) {
  return (void **)((char *)t + STACK_DEEP) + c * DEEPAREA + 1;
}

static __attribute__((noinline)) void **heap_row(const thread *t, unsigned c) {
  void **front = heap_front(t, c);
  return c >= SMALL || (t->end[c] > front && t->end[c] <= front + ROW)
             ? front
             : heap_deep(t, c);
}

static inline char *heap_start(const nalloc_heap *heap, const span *s) {
  return heap->base + ((size_t)(s - heap->desc) << SHIFT);
}

static inline size_t heap_slot(const nalloc_heap *heap, const span *s,
                               const void *p) {
  return ((uint64_t)((const char *)p - heap_start(heap, s)) * s->inv) >> 48;
}

/* An object of a big span may own several slots in a row: bit k of the span's
 * extent word, the fifth of its block's loc words, is set for each slot that
 * continues the object before it. Only the span's owner changes it, and the
 * span says so (ext) in its tag, so that frees of its objects take the slow
 * path. */
static inline uint64_t *heap_ext(const nalloc_heap *heap, const span *s) {
  return &heap->loc[(size_t)(s - heap->desc) * 64 + 4];
}

static inline void heap_cont(const nalloc_heap *heap, const span *s,
                             uint64_t keep) {
  uint64_t *word = heap_ext(heap, s);
  __atomic_store_n(word, __atomic_load_n(word, __ATOMIC_RELAXED) & keep,
                   __ATOMIC_RELAXED);
}

/* The slots of the object at slot k: it and the ones that continue it. */
static inline unsigned heap_extent(const nalloc_heap *heap, const span *s,
                                   size_t k) {
  uint64_t after =
      __atomic_load_n(heap_ext(heap, s), __ATOMIC_RELAXED) >> k >> 1;
  return 1 + (unsigned)__builtin_ctzll(~after);
}

/* Slots no object may start on until the span is empty, the sixth word: the
 * one that ends the span, left by an object that could not grow. Handed out
 * again they would be the next object's, which could not grow either, for ever.
 * They count as in use. */
static inline uint64_t *heap_dead(const nalloc_heap *heap, const span *s) {
  return heap_ext(heap, s) + 1;
}

/* Span s has nothing in use, or only the dead. */
static inline bool heap_spent(const nalloc_heap *heap, const span *s) {
  return s->used == 0 || (s->ext && s->used == (uint32_t)__builtin_popcountll(
                                                   *heap_dead(heap, s)));
}

/* The bytes of the object at p of span s, for any thread that holds it. */
static inline size_t heap_capacity(const nalloc_heap *heap, const span *s,
                                   const void *p) {
  return s->cls == LARGE ? (size_t)s->blocks << SHIFT
         : s->ext
             ? heap_extent(heap, s, heap_slot(heap, s, p)) * (size_t)s->stride
             : s->stride;
}

/* Big classes' unpadded spans, for aligned requests, take no part in the masks
 * of spans with words to take. */
static inline bool heap_plain_span(const span *s) {
  return s->stride == class_size(s->cls) && s->stride >= BIG;
}

/* A group given back, else one never used. A free group's queue is closed and
 * empty: its tail links the list, and it reopens where its head is. */
static uint32_t heap_galloc(nalloc_heap *heap) {
  uint64_t h = atomic_load_explicit(&heap->gfree, memory_order_acquire);
  while ((uint32_t)h != 0 &&
         !atomic_compare_exchange_weak_explicit(
             &heap->gfree, &h,
             ((h >> 32) + 1) << 32 |
                 (uint32_t)atomic_load_explicit(
                     &heap_g(heap, (uint32_t)h)->tail, memory_order_relaxed),
             memory_order_acquire, memory_order_acquire)) {
  }
  size_t id = (uint32_t)h;
  if (id == 0) {
    if (NEEDS_EXPLICIT_COMMIT) {
      size_t top = heap->gtop;
      do {
        id = top + 1;
        if (id > heap->gmax ||
            !mem_commit(heap_g(heap, (uint32_t)id), sizeof(grp))) {
          return 0;
        }
      } while (!atomic_compare_exchange_weak(&heap->gtop, &top, id));
    } else {
      id = ++heap->gtop;
    }
  }
  if (id > heap->gmax) {
    return 0;
  }
  grp *q = heap_g(heap, (uint32_t)id);
  memset(&q->avail, 0, offsetof(grp, tail) - offsetof(grp, avail));
  atomic_store_explicit(&q->tail, MAIL_OPEN | q->head, memory_order_relaxed);
  return (uint32_t)id;
}

static void heap_gfree(nalloc_heap *heap, uint32_t id) {
  uint64_t h = atomic_load_explicit(&heap->gfree, memory_order_relaxed);
  do {
    atomic_store_explicit(&heap_g(heap, id)->tail, (uint32_t)h,
                          memory_order_relaxed);
  } while (!atomic_compare_exchange_weak_explicit(
      &heap->gfree, &h, ((h >> 32) + 1) << 32 | id, memory_order_release,
      memory_order_relaxed));
}

/* Give span s a place in the thread's groups of its class; false if there is
 * no group to be had. */
static bool heap_join(nalloc_heap *heap, thread *t, span *s) {
  unsigned c = s->cls;
  uint32_t id = heap_lane(t, c)->gh, tail = 0;
  while (id != 0 && ~heap_g(heap, id)->occ == 0) {
    tail = id;
    id = heap_g(heap, id)->next;
  }
  if (id == 0) {
    if ((id = heap_galloc(heap)) == 0) {
      return false;
    }
    if (tail != 0) {
      heap_g(heap, tail)->next = id;
    } else {
      heap_lane(t, c)->gh = id;
    }
  }
  grp *q = heap_g(heap, id);
  uint32_t i = (uint32_t)__builtin_ctzll(~q->occ);
  q->occ |= UINT64_C(1) << i;
  q->blk[i] = (uint32_t)(s - heap->desc);
  __atomic_store_n(&s->sid, id << 6 | i, __ATOMIC_RELAXED);
  if (s->mask != 0 && !heap_plain_span(s)) {
    q->avail |= UINT64_C(1) << i;
  }
  return true;
}

static void heap_leave(nalloc_heap *heap, thread *t, const span *s) {
  grp *q = heap_g(heap, s->sid >> 6);
  q->occ &= ~(UINT64_C(1) << (s->sid & 63));
  q->avail &= ~(UINT64_C(1) << (s->sid & 63));
  heap_lane(t, s->cls)->plain =
      heap_lane(t, s->cls)->plain == s ? NULL : heap_lane(t, s->cls)->plain;
}

/* Let go of an empty span. */
static void heap_drop(nalloc_heap *heap, thread *t, span *s) {
  heap_leave(heap, t, s);
  heap_release(heap, s);
}

/* Freed slots come back to word w of span s, which the thread owns: they were
 * in use, and the span may be left empty. */
static void heap_put(nalloc_heap *heap, thread *t, span *s, size_t w,
                     uint64_t bits) {
  uint64_t *word = &heap->loc[(size_t)(s - heap->desc) * 64 + w];
  uint64_t old = *word;
  *word = old | bits;
  if (old == 0) {
    if (s->mask == 0 && !heap_plain_span(s)) {
      heap_g(heap, s->sid >> 6)->avail |= UINT64_C(1) << (s->sid & 63);
    }
    s->mask |= UINT64_C(1) << w;
  }
  if ((s->used -= (uint32_t)__builtin_popcountll(bits)) == 0) {
    t->emptied |= UINT64_C(1) << s->cls;
  }
}

/* Put (block, word, bits) in the group's queue: once, so that a contended or
 * full queue costs a writer nothing but the old way of posting. */
static bool mail_push(grp *q, size_t block, size_t w, uint64_t bits) {
  uint64_t pos = atomic_load_explicit(&q->tail, memory_order_relaxed),
           head = atomic_load_explicit(&q->head, memory_order_acquire);
  if ((pos & MAIL_OPEN) == 0 || (pos & ~MAIL_OPEN) - head >= MAIL ||
      !atomic_compare_exchange_strong_explicit(&q->tail, &pos, pos + 1,
                                               memory_order_relaxed,
                                               memory_order_relaxed)) {
    return false;
  }
  size_t at = (pos & ~MAIL_OPEN) % MAIL;
  atomic_store_explicit(&q->cell[at].loc, block << 6 | w, memory_order_relaxed);
  atomic_store_explicit(&q->cell[at].bits, bits, memory_order_release);
  return true;
}

/* Slots of word w of span s, which another thread owns, are given back for the
 * owner to find: the word, if it was empty its span, and if that was empty its
 * group are told with an atomic OR each. The span is read first: once the owner
 * has the returns it may release and reopen it. */
static void heap_post_ret(nalloc_heap *heap, span *s, size_t w, uint64_t bits) {
  size_t block = (size_t)(s - heap->desc);
  uint32_t sid = __atomic_load_n(&s->sid, __ATOMIC_RELAXED);
  if (atomic_fetch_or_explicit(&heap->ret[block * 64 + w], bits,
                               memory_order_release) == 0 &&
      atomic_fetch_or_explicit(&s->returned, UINT64_C(1) << w,
                               memory_order_release) == 0 &&
      sid >> 6 != 0) {
    atomic_fetch_or_explicit(&heap_g(heap, sid >> 6)->rpend,
                             UINT64_C(1) << (sid & 63), memory_order_release);
  }
}

static void heap_post(nalloc_heap *heap, span *s, size_t w, uint64_t bits) {
  uint32_t sid = __atomic_load_n(&s->sid, __ATOMIC_RELAXED);
  if (sid >> 6 == 0 ||
      atomic_load_explicit(&s->owner, memory_order_relaxed) == NULL ||
      !mail_push(heap_g(heap, sid >> 6), (size_t)(s - heap->desc), w, bits)) {
    heap_post_ret(heap, s, w, bits);
  }
}

/* Post the slots the thread has gathered for one word of another's span. */
static void heap_publish(nalloc_heap *heap, thread *t) {
  if (t->out.m != 0) {
    heap_post(heap, t->ps, t->pwi, t->out.m);
  }
  t->out = (cell){0};
}

/* Slots of word w of span s, which the thread owns, that others returned. */
static __attribute__((noinline)) void
heap_apply(nalloc_heap *heap, thread *t, span *s, size_t w, uint64_t bits) {
  if (s->ext) { /* what was an object's slots is no more */
    heap_cont(heap, s, ~bits);
  }
  heap_put(heap, t, s, w, bits);
}

/* Take over what other threads returned to the span. */
static void heap_returns(nalloc_heap *heap, thread *t, span *s) {
  if (atomic_load_explicit(&s->returned, memory_order_relaxed) == 0) {
    return;
  }
  size_t block = (size_t)(s - heap->desc);
  for (uint64_t m =
           atomic_exchange_explicit(&s->returned, 0, memory_order_acquire);
       m != 0; m &= m - 1) {
    size_t w = (size_t)__builtin_ctzll(m);
    uint64_t bits = atomic_exchange_explicit(&heap->ret[block * 64 + w], 0,
                                             memory_order_acquire);
    if (bits != 0) {
      heap_apply(heap, t, s, w, bits);
    }
  }
}

/* Take over what other threads put in the group's queue; on close, until its
 * end, and later writers find it closed. */
static __attribute__((noinline)) void heap_gmail(nalloc_heap *heap, thread *t,
                                                 uint32_t id, bool close) {
  grp *q = heap_g(heap, id);
  uint64_t end = close ? atomic_exchange(&q->tail, 0) & ~MAIL_OPEN : 0,
           h = atomic_load_explicit(&q->head, memory_order_relaxed), from = h;
  for (;;) {
    uint64_t bits =
        atomic_load_explicit(&q->cell[h % MAIL].bits, memory_order_acquire);
    if (bits == 0) {
      if (close && h != end) {
        continue; /* a writer has the cell and not yet filled it */
      }
      break;
    }
    uint64_t loc =
        atomic_load_explicit(&q->cell[h % MAIL].loc, memory_order_relaxed);
    atomic_store_explicit(&q->cell[h % MAIL].bits, 0, memory_order_relaxed);
    ++h;
    span *s = &heap->desc[loc >> 6];
    if (atomic_load_explicit(&s->owner, memory_order_relaxed) == t &&
        s->sid >> 6 == id) {
      heap_apply(heap, t, s, loc & 63, bits);
    } else { /* the span has gone to another group */
      heap_post_ret(heap, s, loc & 63, bits);
    }
  }
  if (h != from) {
    atomic_store_explicit(&q->head, h, memory_order_release);
  }
}

/* Take over the returns the class's groups were told of. */
static void heap_remote(nalloc_heap *heap, thread *t, unsigned c) {
  for (uint32_t id = heap_lane(t, c)->gh; id != 0;
       id = heap_g(heap, id)->next) {
    grp *q = heap_g(heap, id);
    if (atomic_load_explicit(
            &q->cell[atomic_load_explicit(&q->head, memory_order_relaxed) %
                     MAIL]
                 .bits,
            memory_order_relaxed) != 0) {
      heap_gmail(heap, t, id, false);
    }
    if (atomic_load_explicit(&q->rpend, memory_order_relaxed) == 0) {
      continue;
    }
    for (uint64_t m =
             atomic_exchange_explicit(&q->rpend, 0, memory_order_acquire);
         m != 0; m &= m - 1) {
      uint32_t i = (uint32_t)__builtin_ctzll(m);
      if (q->occ >> i & 1) {
        heap_returns(heap, t, &heap->desc[q->blk[i]]);
      }
    }
  }
}

/* Big slots, from 8 KiB, have a span of one word of free bits and, in the
 * block's next three words, the slots that were free at the last pass, at the
 * one before, and those whose pages went back (given). */
static inline bool heap_trimmable(const span *s) {
  return s->cls >= SMALL && s->stride >= 2 * MEM_PAGE_SIZE;
}

/* Slots that stayed free through three passes give their pages back, in the
 * part of the heap on small pages. The slot stays usable and its contents
 * do not matter. */
static void heap_trim(nalloc_heap *heap, span *s) {
  size_t block = (size_t)(s - heap->desc);
  if (!heap_trimmable(s) || block >= heap->split) {
    return;
  }
  uint64_t *bits = &heap->loc[block * 64],
           cold = bits[0] & bits[1] & bits[2] & ~bits[3];
  for (uint64_t m = cold; m != 0; m &= m - 1) {
    uintptr_t slot = (uintptr_t)heap_start(heap, s) +
                     (size_t)__builtin_ctzll(m) * s->stride,
              from =
                  (slot + MEM_PAGE_SIZE - 1) & ~(uintptr_t)(MEM_PAGE_SIZE - 1),
              to =
                  (slot + class_size(s->cls)) & ~(uintptr_t)(MEM_PAGE_SIZE - 1);
    mem_discard((void *)from, to - from);
  }
  bits[3] |= cold;
  bits[2] = bits[1] & bits[0];
  bits[1] = bits[0] & ~bits[3];
}

/* The lowest word of freed slots in the class's spans, taken: its bits, or 0
 * if none; its span and number in *sp and *wp. The slots count as in use. */
static __attribute__((noinline)) uint64_t heap_word(nalloc_heap *heap,
                                                    thread *t, unsigned c,
                                                    span **sp, size_t *wp) {
  uint32_t id = heap_lane(t, c)->gc;
  if (id == 0 || heap_g(heap, id)->avail == 0) {
    for (id = heap_lane(t, c)->gh; id != 0 && heap_g(heap, id)->avail == 0;
         id = heap_g(heap, id)->next) {
    }
    heap_lane(t, c)->gc = id;
    if (id == 0) {
      return 0;
    }
  }
  grp *q = heap_g(heap, id);
  uint32_t i = (uint32_t)__builtin_ctzll(q->avail);
  span *s = &heap->desc[q->blk[i]];
  size_t w = (size_t)__builtin_ctzll(s->mask);
  uint64_t *word = &heap->loc[(size_t)q->blk[i] * 64 + w], bits = *word;
  *word = 0;
  if ((s->mask &= s->mask - 1) == 0) {
    q->avail &= ~(UINT64_C(1) << i);
  }
  s->used += (uint32_t)__builtin_popcountll(bits);
  if (heap_trimmable(s)) {
    heap->loc[(size_t)q->blk[i] * 64 + 3] &= ~bits;
  }
  *sp = s;
  *wp = w;
  return bits;
}

/* Bytes of the slots of word w of a span. */
static inline uint32_t heap_span_len(const span *s, size_t w) {
  size_t n = s->slots - w * 64;
  return (uint32_t)(n < 64 ? n : 64) * s->stride;
}

/* Give the cell's free slots back to their word. */
static void heap_uncell(nalloc_heap *heap, thread *t, unsigned c) {
  cell *e = &t->cel[c];
  if (e->p == NULL) {
    return;
  }
  if (e->m != 0) {
    span *s = heap->route[(size_t)(e->p - heap->base) >> SHIFT];
    heap_put(heap, t, s, heap_slot(heap, s, e->p) / 64, e->m);
  }
  *e = (cell){0};
}

/* Give the oldest count of a class's recycled slots back to their words: the
 * row holds only slots of spans the thread owns, which it gives up after this.
 */
static void heap_evict(nalloc_heap *heap, thread *t, unsigned c,
                       unsigned count) {
  void **row = heap_row(t, c);
  for (unsigned i = 0; i < count; ++i) {
    span *s = heap->route[(size_t)((char *)row[i] - heap->base) >> SHIFT];
    size_t slot = heap_slot(heap, s, row[i]);
    heap_put(heap, t, s, slot / 64, UINT64_C(1) << (slot % 64));
  }
  memmove(row, row + count,
          ((size_t)(t->top[c] - row) - count) * sizeof(void *));
  t->top[c] -= count;
}

/* Give a class's recycled slots back, and its row the depth it began at, with
 * the pages of the rest. */
static void heap_drain(nalloc_heap *heap, thread *t, unsigned c) {
  void **row = heap_row(t, c);
  unsigned n = (unsigned)(t->top[c] - row);
  if (n > 0) {
    heap_evict(heap, t, c, n);
  }
  size_t depth = (size_t)(t->end[c] - row), first = class_room(c);
  t->dry &= ~(UINT64_C(1) << c);
  if (row !=
      heap_front(t, c)) { /* back to the front, the deep row's pages go */
    uintptr_t from = (uintptr_t)row & ~(uintptr_t)(MEM_PAGE_SIZE - 1),
              to = ((uintptr_t)(row + depth) + MEM_PAGE_SIZE - 1) &
                   ~(uintptr_t)(MEM_PAGE_SIZE - 1);
    mem_decommit((void *)from, to - from);
    t->top[c] = heap_front(t, c);
    t->end[c] = t->top[c] + first;
  } else {
    t->end[c] = row + first;
  }
}

/* Take over what other threads returned to span s, and release it if that
 * leaves it empty; false if so. A plain span kept with free slots serves the
 * class's aligned requests if the lane's has none. */
static bool heap_settle(nalloc_heap *heap, thread *t, span *s) {
  heap_returns(heap, t, s);
  if (heap_spent(heap, s)) {
    heap_drop(heap, t, s);
    return false;
  }
  span **plain = &heap_lane(t, s->cls)->plain;
  if (heap_plain_span(s) && s->mask != 0 &&
      (*plain == NULL || (*plain)->mask == 0)) {
    *plain = s;
  }
  return true;
}

/* Check up to budget of a class's spans from where the last check stopped: take
 * over what other threads returned, release the spans left empty, and give back
 * the pages of big slots that stayed free. */
static void heap_sweep(nalloc_heap *heap, thread *t, unsigned c,
                       unsigned budget) {
  uint32_t id = heap_lane(t, c)->scan >> 6, i = heap_lane(t, c)->scan & 63;
  bool wrapped = false;
  id = id != 0 ? id : heap_lane(t, c)->gh;
  while (id != 0 && budget != 0) {
    grp *q = heap_g(heap, id);
    for (; i < GROUP && budget != 0; ++i) {
      if ((q->occ >> i & 1) == 0) {
        continue;
      }
      --budget;
      span *s = &heap->desc[q->blk[i]];
      if (heap_settle(heap, t, s)) {
        heap_trim(heap, s);
      }
    }
    if (i < GROUP) {
      break;
    }
    i = 0;
    id = q->next;
    if (id == 0 && !wrapped) {
      id = heap_lane(t, c)->gh;
      wrapped = true;
    }
  }
  heap_lane(t, c)->scan = id != 0 ? id << 6 | i : 0;
}

/* Abandon a span the exiting thread still uses for another thread to adopt. */
static __attribute__((cold)) void heap_abandon(nalloc_heap *heap, span *s) {
  atomic_store_explicit(&s->owner, NULL, memory_order_release);
  heap_tag(heap, s, NULL);
  s->next = heap->orphans[s->cls];
  while (!atomic_compare_exchange_weak(&heap->orphans[s->cls], &s->next, s)) {
  }
}

/* Release the abandoned spans that returns from other threads have emptied,
 * which no thread may ever adopt: each class's list is taken whole, and the
 * spans still in use go back. Returns the blocks released. */
size_t heap_reap(nalloc_heap *heap) {
  size_t given = 0;
  for (unsigned c = 0; c < CLASSES; ++c) {
    span *s = atomic_exchange(&heap->orphans[c], NULL);
    for (span *next; s != NULL; s = next) {
      next = s->next;
      size_t block = (size_t)(s - heap->desc);
      for (uint64_t m =
               atomic_exchange_explicit(&s->returned, 0, memory_order_acquire);
           m != 0; m &= m - 1) {
        size_t w = (size_t)__builtin_ctzll(m);
        uint64_t bits = atomic_exchange_explicit(&heap->ret[block * 64 + w], 0,
                                                 memory_order_acquire);
        if (s->ext) { /* what was an object's slots is no more */
          heap_cont(heap, s, ~bits);
        }
        heap->loc[block * 64 + w] |= bits;
        s->mask |= (uint64_t)(bits != 0) << w;
        s->used -= (uint32_t)__builtin_popcountll(bits);
      }
      if (heap_spent(heap, s)) {
        given += s->blocks;
        heap_release(heap, s);
      } else {
        heap_abandon(heap, s);
      }
    }
  }
  return given;
}

/* Return the thread's recycled slots, kept run and empty spans, and the blocks
 * that gave back; on exit, abandon the rest for another thread of the heap to
 * adopt. */
static __attribute__((noinline)) size_t heap_flush(nalloc_heap *heap, thread *t,
                                                   bool exiting) {
  size_t given = 0;
  heap_publish(heap, t);
  if (t->spare) {
    given += t->spare->blocks;
    heap_release(heap, t->spare);
    t->spare = NULL;
  }
  for (unsigned c = 0; c < CLASSES; ++c) {
    if (t->end[c] == NULL) {
      continue;
    }
    heap_drain(heap, t, c);
    heap_uncell(heap, t, c);
    for (uint32_t id = heap_lane(t, c)->gh, next; id != 0; id = next) {
      grp *q = heap_g(heap, id);
      next = q->next;
      heap_gmail(heap, t, id, exiting);
      for (uint32_t i = 0; i < GROUP; ++i) {
        if ((q->occ >> i & 1) == 0) {
          continue;
        }
        span *s = &heap->desc[q->blk[i]];
        size_t blocks = s->blocks;
        if (!heap_settle(heap, t, s)) {
          given += blocks;
        } else if (exiting) {
          heap_leave(heap, t, s);
          heap_abandon(heap, s);
        }
      }
      if (exiting) {
        heap_gfree(heap, id);
      }
    }
  }
  return given;
}

/* A class in use has its lane, cleared of what a thread before left in the
 * slot, and its row. */
static void heap_classinit(thread *t, unsigned c) {
  lane *l = heap_lane(t, c);
  memset(l, 0, offsetof(lane, row) + sizeof(void *));
  t->top[c] = l->row + 1;
  t->end[c] = t->top[c] + class_room(c);
}

/* Take over abandoned spans of class c until one has a word of free slots, of a
 * plain span if plain; the rest stay for other threads, which would otherwise
 * open spans of their own while this one holds room it does not use. */
static __attribute__((cold)) void heap_adopt(nalloc_heap *heap, thread *t,
                                             unsigned c, bool plain) {
  span *s = atomic_exchange(&heap->orphans[c], NULL);
  bool found = false;
  for (span *next; s != NULL; s = next) {
    next = s->next;
    if (found || !heap_join(heap, t, s)) {
      heap_abandon(heap, s);
      continue;
    }
    atomic_store_explicit(&s->owner, t, memory_order_relaxed);
    heap_tag(heap, s, t);
    found =
        heap_settle(heap, t, s) && s->mask != 0 && heap_plain_span(s) == plain;
  }
}

/* Runs at thread exit, and on detach, on the exiting thread. The record is in
 * the thread's slot, so the slot goes last. */
__attribute__((cold)) void heap_exit(void *argument) {
  thread *t = argument;
  nalloc_heap *heap = t->heap;
  /* A thread that gives back eight blocks or more leaves memory idle that no
   * later free may come to purge: those blocks do not wait out the delay. */
  if (heap_flush(heap, t, true) >= CHUNK / 4 && heap->delay != UINT32_MAX) {
    pool_purge(heap, pool_now() + heap->delay);
  }
  t->live = false;
  last = last == t ? NULL : last;
  here = here == t ? &idle : here;
  /* Release: what the thread did is seen by whoever counts it gone. */
  atomic_fetch_sub_explicit(&heap->threads, 1, memory_order_release);
  stack_release(t);
}

/* Register the calling thread, with a record at the start of a slot of its
 * own. A slot taken again holds what the last thread left. Registering may
 * allocate (glibc grows its key table); that reenters through the record set
 * up here. */
static __attribute__((noinline)) thread *heap_attach(nalloc_heap *heap) {
  thread *t = region_boot(heap) ? (thread *)stack_claim() : NULL;
  if (t == NULL) {
    return NULL;
  }
  if (SET_KEY_BEFORE_PUBLISH && !thread_key_set(heap->key, t)) {
    stack_release(t);
    return NULL;
  }
  *t = idle;
  t->heap = heap;
  t->live = true;
  atomic_fetch_add_explicit(&heap->threads, 1, memory_order_relaxed);
  here = heap == &process ? t : here;
  last = heap == &process ? last : t;
  if (!SET_KEY_BEFORE_PUBLISH) {
    (void)thread_key_set(heap->key, t);
  }
#if HAS_FORK
  if (heap == &process) {
    static thread_once_t forks = THREAD_ONCE_INIT;
    thread_once(&forks, heap_forks);
  }
#endif
  return t;
}

/* Open a span of class c with the given stride: the fewest whole blocks that
 * hold sixteen slots, as many slots as fit in them, every slot free. */
static __attribute__((noinline)) span *heap_open(nalloc_heap *heap, thread *t,
                                                 unsigned c, uint32_t stride) {
  size_t n = ((size_t)stride * 16 + BLOCK - 1) >> SHIFT;
  n = n ? n : 1;
  /* A thread's first span of a class stays on small pages; one that needs
   * another has shown it fills them, and goes where huge pages are asked,
   * unless it is half a huge page or more: its slots are freed one by one, and
   * a huge page keeps all of them resident while any is used. */
  bool huge = n * 2 < CHUNK && heap_lane(t, c)->gh != 0 &&
              heap_g(heap, heap_lane(t, c)->gh)->occ != 0;
  size_t i = pool_take(heap, n, 1, huge);
  if (i == SIZE_MAX) { /* the pool is full: give back what is idle */
    heap_flush(heap, t, false);
    i = pool_take(heap, n, 1, huge);
  }
  if (i == SIZE_MAX) {
    return NULL;
  }
  span *s = &heap->desc[i];
  *s = (span){.inv = ((UINT64_C(1) << 48) + stride - 1) / stride,
              .stride = stride,
              .blocks = (unsigned)n & 0xFFFFFFU,
              .cls = c & 0x7FU};
  atomic_init(&s->returned, 0);
  size_t slots = (n << SHIFT) / stride, words = (slots + 63) / 64;
  s->slots = (uint32_t)slots;
  for (size_t w = 0; w < words; ++w) {
    size_t k = slots - w * 64;
    heap->loc[i * 64 + w] = k >= 64 ? UINT64_MAX : (UINT64_C(1) << k) - 1;
  }
  s->mask = words == 64 ? UINT64_MAX : (UINT64_C(1) << words) - 1;
  if (heap_trimmable(s)) {
    heap->loc[i * 64 + 1] = heap->loc[i * 64 + 2] = heap->loc[i * 64 + 3] = 0;
  }
  if (c >= SMALL) { /* a big span has one word of slots: see heap_ext */
    heap->loc[i * 64 + 4] = heap->loc[i * 64 + 5] = 0;
  }
  atomic_init(&s->owner, t);
  for (size_t k = 0; k < n; ++k) {
    heap->route[i + k] = s;
  }
  heap_tag(heap, s, t);
  if (!heap_join(heap, t, s)) {
    heap_release(heap, s);
    return NULL;
  }
  return s;
}

/* A run of blocks. With zero, its bytes are zeroed, but only blocks that were
 * ever written: blocks never used or given back are zero pages already. */
static void *heap_large(nalloc_heap *heap, thread *t, size_t size, size_t align,
                        bool zero) {
  if (!t->live && (t = heap_attach(heap)) == NULL) {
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

/* Each pass over another class gives its recycled slots and cell back, so a
 * class that is idle lets its spans go, and checks some of its spans. */
static void heap_tend(nalloc_heap *heap, thread *t, unsigned c,
                      uint32_t spans) {
  heap_remote(heap, t, c);
  void **row = heap_row(t, c);
  uint32_t n = (uint32_t)(t->top[c] - row);
  bool deep = (size_t)(t->end[c] - row) > class_room(c),
       moved = n != heap_lane(t, c)->fill;
  heap_lane(t, c)->fill = n;
  if (!deep || !moved) { /* a deep row still in use stays */
    heap_uncell(heap, t, c);
    heap_drain(heap, t, c);
    heap_lane(t, c)->fill = 0;
  }
  heap_sweep(heap, t, c, spans);
}

/* Take what other threads returned, adopt abandoned spans, or open one, until
 * the class has a word of freed slots; false if there is no memory. */
static bool heap_more(nalloc_heap *heap, thread *t, unsigned c) {
  heap_remote(heap, t, c);
  if (heap_lane(t, c)->gc == 0 ||
      heap_g(heap, heap_lane(t, c)->gc)->avail == 0) {
    heap_sweep(heap, t, c, GROUP);
  }
  if (heap->orphans[c] != NULL) {
    heap_adopt(heap, t, c, false);
  }
  uint32_t id = heap_lane(t, c)->gh;
  for (; id != 0 && heap_g(heap, id)->avail == 0; id = heap_g(heap, id)->next) {
  }
  return id != 0 || heap_open(heap, t, c, class_stride(c)) != NULL;
}

/* Between refills, each pass over another class gives its recycled slots and
 * cell back, so a class that is idle lets its spans go: one with a span left
 * empty, if any, else the next in turn. */
static void heap_pace(nalloc_heap *heap, thread *t, unsigned c) {
  uint64_t gone = t->emptied & ~(UINT64_C(1) << c);
  if (gone != 0) {
    unsigned other = (unsigned)__builtin_ctzll(gone);
    t->emptied &= ~(UINT64_C(1) << other);
    heap_tend(heap, t, other, UINT32_MAX);
  } else if ((++t->slows & (TICK - 1)) == 0) {
    unsigned other = ++t->tick % CLASSES;
    if (other != c && t->end[other] != NULL) {
      heap_tend(heap, t, other, SWEEP);
    }
  }
}

/* Take the lowest word of freed slots in the class's spans as the cell, opening
 * or adopting spans if there is none; false if there is no memory. */
static bool heap_gather(nalloc_heap *heap, thread *t, unsigned c) {
  span *s;
  size_t w;
  uint64_t m;
  while ((m = heap_word(heap, t, c, &s, &w)) == 0) {
    if (!heap_more(heap, t, c)) {
      return false;
    }
  }
  t->cel[c] = (cell){.m = m,
                     .p = heap_start(heap, s) + w * 64 * s->stride,
                     .inv = s->inv,
                     .stride = s->stride,
                     .len = heap_span_len(s, w)};
  return true;
}

/* The recycled slots and cell had nothing. A class whose span would take more
 * than an eighth of the heap takes a run per object, of the unpadded size. */
static __attribute__((noinline)) void *heap_refill(nalloc_heap *heap, thread *t,
                                                   unsigned c) {
  if (!t->live && (t = heap_attach(heap)) == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  if (t->end[c] == NULL) {
    heap_classinit(t, c);
  }
  t->dry |= UINT64_C(1) << c;
  heap_publish(heap, t);
  if (class_size(c) >= BIG && (size_t)class_stride(c) * 128 > heap->size) {
    return heap_large(heap, t, class_size(c), 1, false);
  }
  heap_pace(heap, t, c);
  heap_remote(heap, t, c);
  if (!heap_gather(heap, t, c)) {
    errno = ENOMEM;
    return NULL;
  }
  cell *e = &t->cel[c];
  uint64_t m = e->m;
  e->m = m & (m - 1);
  return e->p + (size_t)__builtin_ctzll(m) * e->stride;
}

static inline __attribute__((always_inline)) void *
heap_serve(nalloc_heap *heap, thread *t, size_t n) {
  size_t c;
  if (__builtin_expect(n <= 1024, 1)) {
    c = class_small[(n + 15) >> 4];
  } else if (n <= MAX_FIXED) {
    c = class_of(n);
  } else {
    return heap_large(heap, t, n, 1, false);
  }
  void **q = t->top[c];
  void *p = q[-1];
  if (p != NULL) {
    t->top[c] = q - 1;
    return p;
  }
  cell *e = &t->cel[c];
  uint64_t m = e->m;
  if (m != 0) {
    e->m = m & (m - 1);
    return e->p + (size_t)__builtin_ctzll(m) * e->stride;
  }
  return heap_refill(heap, t, (unsigned)c);
}

/* A free of a slot with no record to keep it in, or of a large run: a slot goes
 * to its span's owner, a run is kept for the next request of its size or given
 * back. */
static __attribute__((noinline)) void
heap_free_bare(nalloc_heap *heap, thread *t, void *p, unsigned c) {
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
  heap_post_ret(heap, s, slot / 64, UINT64_C(1) << (slot % 64));
}

/* A free that overflows the row within reach of the last one that did, half a
 * row and a word of slots, is part of a run of slots freed in order: the cell
 * moves to its word, so the rest of the run goes to one word at a time and the
 * row is left alone. */
static void heap_recell(nalloc_heap *heap, thread *t, unsigned c, void *p) {
  heap_uncell(heap, t, c);
  span *s = heap->route[(size_t)((char *)p - heap->base) >> SHIFT];
  size_t slot = heap_slot(heap, s, p), w = slot / 64;
  uint64_t *word = &heap->loc[(size_t)(s - heap->desc) * 64 + w], bits = *word;
  if (bits != 0) {
    *word = 0;
    if ((s->mask &= ~(UINT64_C(1) << w)) == 0) {
      heap_g(heap, s->sid >> 6)->avail &= ~(UINT64_C(1) << (s->sid & 63));
    }
    s->used += (uint32_t)__builtin_popcountll(bits);
    if (heap_trimmable(s)) {
      heap->loc[(size_t)(s - heap->desc) * 64 + 3] &= ~bits;
    }
  }
  t->cel[c] = (cell){.m = bits | UINT64_C(1) << (slot % 64),
                     .p = heap_start(heap, s) + w * 64 * s->stride,
                     .inv = s->inv,
                     .stride = s->stride,
                     .len = heap_span_len(s, w)};
}

/* A free that overflows the class's recycled slots gives the oldest half back
 * to their words and keeps this one. Out of line: a free that recycles saves
 * no registers. */
static __attribute__((noinline)) void heap_spill(nalloc_heap *heap, thread *t,
                                                 void *p, unsigned c) {
  if (!t->live) {
    heap_free_bare(heap, t, p, c);
    return;
  }
  if (t->end[c] == NULL) {
    heap_classinit(t, c);
  } else {
    uint64_t reach = (uint64_t)class_stride(c) *
                     ((uint64_t)(t->end[c] - heap_row(t, c)) / 2 + 64),
             gap = (uintptr_t)p - (uintptr_t)heap_lane(t, c)->sp + reach;
    heap_lane(t, c)->sp = p;
    if (gap <= 2 * reach) { /* a run: the slots this side of the last */
      heap_recell(heap, t, c, p);
      return;
    }
    size_t depth = (size_t)(t->end[c] - heap_row(t, c));
    if ((t->dry >> c & 1) != 0 && depth < class_most(c)) {
      /* Slots ran out since the last overflow: a batch is coming and going,
       * so keep more of it, if its words can be had. */
      t->dry &= ~(UINT64_C(1) << c);
      void **row = heap_row(t, c);
      depth += depth * 2 <= class_most(c) ? depth : class_most(c) - depth;
      if (mem_commit(heap_deep(t, c) - 1, (depth + 1) * sizeof(void *))) {
        if (depth > ROW && row == heap_front(t, c)) { /* to its own area */
          void **deep = heap_deep(t, c);
          size_t held = (size_t)(t->top[c] - row);
          deep[-1] = NULL;
          memcpy(deep, row, held * sizeof(void *));
          t->top[c] = deep + held;
          row = deep;
        }
        t->end[c] = row + depth;
        *t->top[c]++ = p;
        return;
      }
    }
    heap_evict(heap, t, c, (unsigned)(t->top[c] - heap_row(t, c) + 1) / 2);
  }
  *t->top[c]++ = p;
}

/* A free of a slot of a span the thread owns: onto the class's row, else into
 * the cell's word, else the row is made room in. */
static inline __attribute__((always_inline)) void
heap_free_own(nalloc_heap *heap, thread *t, void *p, unsigned c) {
  void **q = t->top[c];
  if (q < t->end[c]) {
    *q = p;
    t->top[c] = q + 1;
    return;
  }
  cell *e = &t->cel[c]; /* a slot of the cell's word joins the cell */
  uint64_t d = (uintptr_t)p - (uintptr_t)e->p;
  if (d < e->len) {
    e->m |= UINT64_C(1) << ((d * e->inv) >> 48);
    return;
  }
  heap_spill(heap, t, p, c);
}

/* A free in a span that has objects of several slots: all of the object's slots
 * go back, to the word, or the cell's if it is of this span, when the thread
 * owns the span, and are posted to the owner if not. */
static __attribute__((noinline)) void
heap_free_extent(nalloc_heap *heap, thread *t, void *p, uint64_t tag) {
  span *s = heap->route[(size_t)((char *)p - heap->base) >> SHIFT];
  size_t slot = heap_slot(heap, s, p);
  unsigned n = heap_extent(heap, s, slot), c = (unsigned)(tag & 63);
  uint64_t bits = UINT64_MAX >> (64 - n) << slot;
  if (t == NULL || tag - (uintptr_t)t - 64 >= 64) {
    heap_post(heap, s, 0, bits);
  } else if (n == 1) {
    heap_free_own(heap, t, p, c);
  } else {
    heap_cont(heap, s, ~bits);
    cell *e = &t->cel[c];
    if (e->p == heap_start(heap, s)) {
      e->m |= bits;
    } else {
      heap_put(heap, t, s, 0, bits);
    }
  }
}

/* A free of another thread's slot: it is not kept, since the thread would hand
 * it out again and its objects would come to live in spans of others, which
 * they pin. It is gathered with the others of its word, which are posted
 * together when a slot of another word comes. */
static __attribute__((noinline)) void
heap_free_foreign(nalloc_heap *heap, thread *t, void *p, unsigned c) {
  if (t != NULL && t->live && c < CLASSES) {
    heap_publish(heap, t);
    span *s = heap->route[(size_t)((char *)p - heap->base) >> SHIFT];
    size_t slot = heap_slot(heap, s, p), w = slot / 64;
    t->ps = s;
    t->pwi = w;
    t->out = (cell){.m = UINT64_C(1) << (slot % 64),
                    .p = heap_start(heap, s) + w * 64 * s->stride,
                    .inv = s->inv,
                    .stride = s->stride,
                    .len = heap_span_len(s, w)};
    return;
  }
  heap_free_bare(heap, t, p, c);
}

/* t is the caller's record in the heap, or NULL if it has none. The address
 * check lets NULL and pointers of no heap fall through. */
static inline __attribute__((always_inline)) void
heap_give_back(nalloc_heap *heap, thread *t, void *p) {
  uintptr_t off = (uintptr_t)p - (uintptr_t)heap->base;
  if (off >= heap->size) {
    return;
  }
  uint64_t tag = atomic_load_explicit(&heap->tag[off >> SHIFT],
                                      memory_order_relaxed),
           c = tag - (uintptr_t)t; /* the class if t owns the span */
  if (__builtin_expect(t != NULL && c < 64, 1)) {
    heap_free_own(heap, t, p, (unsigned)c);
  } else if (__builtin_expect((tag & 64) != 0, 0)) {
    heap_free_extent(heap, t, p, tag);
  } else {
    if (t != NULL) { /* a slot of the word gathered joins it */
      uint64_t d = (uintptr_t)p - (uintptr_t)t->out.p;
      if (d < t->out.len) {
        t->out.m |= UINT64_C(1) << ((d * t->out.inv) >> 48);
        return;
      }
    }
    heap_free_foreign(heap, t, p, (unsigned)(tag & 63));
  }
}

/* The calling thread's record in a heap, if it has one. */
static thread *heap_self(nalloc_heap *heap) {
  if (heap == &process) {
    return here->live ? here : NULL;
  }
  if (last == NULL || last->heap != heap) {
    thread *t = thread_key_get(heap->key);
    last = t != NULL ? t : last;
    return t;
  }
  return last;
}

/* ...or a fresh one. The process heap registers in its slow path. */
static thread *heap_mine(nalloc_heap *heap) {
  thread *t = heap_self(heap);
  t = t != NULL ? t : heap_attach(heap);
  errno = t == NULL ? ENOMEM : errno;
  return t;
}

/* The record reached through one load: the compiler would otherwise load it
 * again for every field. */
static inline thread *heap_here(void) {
  thread *t = here;
  __asm__("" : "+r"(t));
  if (t == NULL) {
    __builtin_unreachable();
  }
  return t;
}

static inline nalloc_heap *heap_pick(nalloc_heap *heap) {
  return heap != NULL ? heap : &process;
}

void *nalloc_heap_alloc(nalloc_heap *heap, size_t size) {
  if (heap == NULL) {
    return heap_serve(&process, heap_here(), size);
  }
  thread *t = heap_mine(heap);
  return t == NULL ? NULL : heap_serve(heap, t, size);
}

void nalloc_heap_free(nalloc_heap *heap, void *pointer) {
  if (heap == NULL) {
    heap_give_back(&process, heap_here(), pointer);
  } else {
    heap_give_back(heap, heap_self(heap), pointer);
  }
}

size_t nalloc_heap_usable_size(nalloc_heap *heap, const void *pointer) {
  heap = heap_pick(heap);
  uintptr_t off = (uintptr_t)pointer - (uintptr_t)heap->base;
  if (off >= heap->size) {
    return 0;
  }
  span *s = heap->route[off >> SHIFT];
  return heap_capacity(heap, s, pointer);
}

void *nalloc_heap_calloc(nalloc_heap *heap, size_t count, size_t size) {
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
  void *p = nalloc_heap_alloc(heap, bytes);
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

/* The caller's record if it owns big span s, whose slots only it may claim. */
static thread *heap_owner(nalloc_heap *heap, const span *s) {
  if (s->cls < SMALL || s->cls >= LARGE || heap_plain_span(s)) {
    return NULL;
  }
  thread *t = heap == NULL ? heap_here() : heap_self(heap);
  return t != NULL && t->live && atomic_load(&s->owner) == t ? t : NULL;
}

/* An object of a big span grows in place when the slots after it are free, in
 * the word or in the cell of the span's owner. */
static __attribute__((noinline)) bool heap_extend(nalloc_heap *heap, span *s,
                                                  void *p, size_t size) {
  thread *t = heap_owner(heap, s);
  heap = heap_pick(heap);
  if (t == NULL || size > (size_t)s->slots * s->stride) {
    return false;
  }
  size_t k = heap_slot(heap, s, p), have = heap_extent(heap, s, k),
         want = (size + s->stride - 1) / s->stride;
  uint64_t need = ((UINT64_C(1) << (want - have)) - 1) << (k + have),
           *word = &heap->loc[(size_t)(s - heap->desc) * 64];
  cell *e = &t->cel[s->cls];
  uint64_t held = e->p == heap_start(heap, s) ? e->m & need : 0,
           free = *word & need;
  if ((held | free) != need) {
    return false;
  }
  e->m &= ~held;
  if (free != 0) {
    *word &= ~free;
    if (*word == 0 && (s->mask &= ~UINT64_C(1)) == 0) {
      heap_g(heap, s->sid >> 6)->avail &= ~(UINT64_C(1) << (s->sid & 63));
    }
    s->used += (uint32_t)__builtin_popcountll(free);
    if (heap_trimmable(s)) {
      word[3] &= ~free;
    }
  }
  uint64_t *ext = heap_ext(heap, s);
  __atomic_store_n(ext, __atomic_load_n(ext, __ATOMIC_RELAXED) | need,
                   __ATOMIC_RELAXED);
  if (!s->ext) {
    atomic_store_explicit(&s->ext, true, memory_order_relaxed);
    heap_tag(heap, s, t);
  }
  return true;
}

/* The object at p of span s has been copied into one of size bytes. A slot of
 * the caller's goes back to its word, not onto the row: it would be the next
 * one taken, with the neighbour that stopped its growth still in use. One that
 * ends the span is kept out of use, since no object can grow there. */
static __attribute__((noinline)) void heap_outgrown(nalloc_heap *heap, span *s,
                                                    void *p, size_t size) {
  thread *t = heap_owner(heap, s);
  if (t == NULL) {
    nalloc_heap_free(heap, p);
    return;
  }
  nalloc_heap *h = heap_pick(heap);
  size_t slot = heap_slot(h, s, p);
  uint64_t bits = UINT64_MAX >> (64 - heap_extent(h, s, slot)) << slot;
  heap_cont(h, s, ~bits);
  if (slot + (size + s->stride - 1) / s->stride <= s->slots) {
    heap_put(h, t, s, 0, bits);
    return;
  }
  *heap_dead(h, s) |= bits;
  if (!s->ext) {
    atomic_store_explicit(&s->ext, true, memory_order_relaxed);
    heap_tag(h, s, t);
  }
}

/* A shrink keeps the object where it is, and gives back what it can: the tail
 * blocks of a run that stays at least half a block full, and the slot of an
 * object that falls below a quarter of it, for one of its size. */
static __attribute__((noinline)) void *heap_shrink(nalloc_heap *heap, span *s,
                                                   void *pointer, size_t size,
                                                   size_t have) {
  nalloc_heap *h = heap_pick(heap);
  if (s->cls == LARGE && size > BLOCK / 2) {
    size_t n = (size + BLOCK - 1) >> SHIFT;
    if (n < s->blocks) {
      pool_give(h, (size_t)(s - h->desc) + n, s->blocks - n);
      s->blocks = (unsigned)n & 0xFFFFFFU;
    }
  } else if (s->cls >= SMALL && size < have / 4 && have - size >= BIG) {
    void *smaller = nalloc_heap_alloc(heap, size);
    if (smaller != NULL) {
      memcpy(smaller, pointer, size);
      nalloc_heap_free(heap, pointer);
      return smaller;
    }
  }
  return pointer;
}

void *nalloc_heap_realloc(nalloc_heap *heap, void *pointer, size_t size) {
  if (pointer == NULL) {
    return nalloc_heap_alloc(heap, size);
  }
  if (size == 0) {
    nalloc_heap_free(heap, pointer);
    return NULL;
  }
  nalloc_heap *h = heap_pick(heap);
  span *s = h->route[((uintptr_t)pointer - (uintptr_t)h->base) >> SHIFT];
  size_t have = heap_capacity(h, s, pointer);
  if (size < have) {
    bool gives = s->cls == LARGE || (s->cls >= SMALL && size < have / 4);
    return gives ? heap_shrink(heap, s, pointer, size, have) : pointer;
  }
  if (size <= have || heap_grow(h, s, size) ||
      (s->cls >= SMALL && heap_extend(heap, s, pointer, size))) {
    return pointer;
  }
  thread *t = size > BLOCK ? heap_mine(h) : NULL; /* a run, to grow in place */
  void *moved = size <= BLOCK ? nalloc_heap_alloc(heap, size)
                : t           ? heap_large(h, t, size, 1, false)
                              : NULL;
  if (moved) {
    memcpy(moved, pointer, have);
    if (s->cls >= SMALL) {
      heap_outgrown(heap, s, pointer, size);
    } else {
      nalloc_heap_free(heap, pointer);
    }
  }
  return moved;
}

/* A slot of big class c aligned to align beyond 64 bytes: the newest recycled
 * slot if it is, else one from a plain span, whose stride is the class size, a
 * multiple of the alignment, rather than the padded one. A sweep or adoption
 * finds another plain span with free slots, else one is opened. */
static __attribute__((noinline)) void *heap_plain(nalloc_heap *heap, thread *t,
                                                  unsigned c, size_t align) {
  void **q = t->top[c]; /* reads NULL until the class is used */
  if (__builtin_expect(q[-1] != NULL && ((uintptr_t)q[-1] & (align - 1)) == 0,
                       1)) {
    t->top[c] = q - 1;
    return q[-1];
  }
  if (t->end[c] == NULL) {
    heap_classinit(t, c);
  }
  for (bool again = false;; again = true) {
    span *s = heap_lane(t, c)->plain;
    if (s != NULL) {
      heap_returns(heap, t, s);
      uint64_t *word = &heap->loc[(size_t)(s - heap->desc) * 64], bits = *word;
      if (bits != 0) {
        *word = bits & (bits - 1);
        word[3] &= *word | ~bits; /* the slot taken loses its given mark */
        s->mask = *word != 0;
        s->used++;
        return heap_start(heap, s) + (size_t)__builtin_ctzll(bits) * s->stride;
      }
    }
    if (again) {
      errno = ENOMEM;
      return NULL;
    }
    heap_sweep(heap, t, c, GROUP);
    if (heap->orphans[c] != NULL) {
      heap_adopt(heap, t, c, true);
    }
    s = heap_lane(t, c)->plain;
    if ((s == NULL || s->mask == 0) &&
        (s = heap_open(heap, t, c, class_size(c))) != NULL) {
      heap_lane(t, c)->plain = s;
    }
  }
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
    if (rounded > MAX_FIXED || alignment <= 64) { /* padding is 64 bytes */
      return nalloc_heap_alloc(heap, rounded);
    }
    unsigned c =
        rounded <= 1024 ? class_small[(rounded + 15) >> 4] : class_of(rounded);
    if (class_size(c) < BIG || /* else a run from refill, on a block */
        (size_t)class_stride(c) * 128 > heap_pick(heap)->size) {
      return nalloc_heap_alloc(heap, rounded);
    }
    heap = heap_pick(heap);
    thread *t = heap_mine(heap);
    return t == NULL ? NULL : heap_plain(heap, t, c, alignment);
  }
  heap = heap_pick(heap);
  thread *t = heap_mine(heap);
  return t == NULL ? NULL : heap_large(heap, t, size, alignment, false);
}

void nalloc_heap_collect(nalloc_heap *heap) {
  heap = heap_pick(heap);
  thread *t = heap_self(heap);
  if (t != NULL) {
    heap_flush(heap, t, false);
    for (unsigned c = 0; c < CLASSES; ++c) {
      if (heap->orphans[c] != NULL) {
        if (t->end[c] == NULL) { /* spans it adopts join the class's lane */
          heap_classinit(t, c);
        }
        heap_adopt(heap, t, c, false);
      }
    }
  }
}

void nalloc_heap_retain(nalloc_heap *heap, size_t milliseconds) {
  heap = heap_pick(heap);
  nalloc_heap_collect(heap);
  heap->delay = milliseconds < UINT32_MAX ? (uint32_t)milliseconds : UINT32_MAX;
  pool_purge(heap, pool_now());
}

/* Only the caller may be registered. Its spans take in what other threads
 * returned or queued to them, and the abandoned spans what was returned to
 * them, so that their words are clean; then every span and run left is
 * released as a free releases it. The queues are empty, so the groups start
 * again unused, and the record as registration leaves it. */
bool nalloc_heap_reset(nalloc_heap *heap) {
  bool own = heap_pick(heap) != &process;
  thread *t = own ? heap_self(heap) : NULL;
  if (!own || atomic_load_explicit(&heap->threads, memory_order_acquire) >
                  (t != NULL)) {
    errno = own ? EBUSY : EINVAL;
    return false;
  }
  if (t != NULL) {
    heap_flush(heap, t, false);
    *t = idle;
    t->heap = heap;
    t->live = true;
  }
  heap_reap(heap);
  memset((void *)heap->orphans, 0, sizeof heap->orphans);
  for (size_t i = 0; i < heap->top; ++i) {
    span *s = heap->route[i];
    if (s == &heap->desc[i]) {
      i += s->blocks - 1;
      heap_release(heap, s);
    }
  }
  heap->gtop = 0;
  heap->gfree = 0;
  return true;
}

__attribute__((cold)) bool nalloc_heap_detach(nalloc_heap *heap) {
  heap = heap_pick(heap);
  thread *t = heap_self(heap);
  if (t != NULL) {
    if (!thread_key_set(heap->key, NULL)) {
      errno = ENOMEM;
      return false;
    }
    heap_exit(t);
  }
  return true;
}
