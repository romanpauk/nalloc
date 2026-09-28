#ifndef NALLOC_INTERNAL_H
#define NALLOC_INTERNAL_H
#define _GNU_SOURCE
#include "heap.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#pragma GCC visibility push(hidden)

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
enum { SMALL = 19, DEEP = 262144 };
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
  _Atomic uint64_t *tag; /* Per block, its span's owner's address + class. */
  _Atomic(span *) orphans[CLASSES];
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
  _Alignas(64) nalloc_heap *heap; /* aligned: a tag is its address + class */
  span *cur[CLASSES];
  /* Each class's recycled slots: row[c] up to top[c], room up to end[c]. The
   * word below each row is never written, so it reads NULL. */
  void **top[CLASSES], **end[CLASSES], **row[CLASSES];
  span *spare;          /* A large run kept for the next request of its size. */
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
  /* Other threads' slots each class freed in a row, and where its recycled
   * slots stood after the last: its own frees since move them up. */
  uint32_t foreign[CLASSES];
  void **mark[CLASSES];
  uint32_t released[CLASSES]; /* The tick of each class's last such release. */
  bool live;
} thread;

extern nalloc_heap process;

/* pool.c: the blocks of a heap, taken and given back in runs. */
bool pool_claim(nalloc_heap *heap, size_t i, size_t n);
size_t pool_take(nalloc_heap *heap, size_t n, size_t align, bool huge);
void pool_give(nalloc_heap *heap, size_t i, size_t n);
void pool_purge(nalloc_heap *heap, uint32_t now);
uint32_t pool_now(void);

/* stack.c: every thread's recycled slots, and records of heaps but the
 * process heap. */
void **stack_claim(void);
void stack_release(thread *t);
void stack_trim(thread *t, unsigned c, uint32_t keep);

/* region.c: a heap's reservation. */
bool region_boot(nalloc_heap *heap);

/* heap.c: spans and threads. */
void heap_exit(void *argument);
void heap_fork(void);

#pragma GCC visibility pop
#endif
