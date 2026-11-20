#ifndef NALLOC_INTERNAL_H
#define NALLOC_INTERNAL_H
#define _GNU_SOURCE
#include "heap.h"

#include <stdatomic.h>
#include <stdint.h>

/* What the core takes from the system: mmap, munmap and madvise; a clock;
 * errno; pthread_once, a key with the thread's exit hook, pthread_atfork;
 * getenv, strtoull and strchr for the process heap's size; memset, memcpy and
 * memmove. A program without a C library defines NALLOC_SYSTEM as a header that
 * declares them under these names, with their types and constants; if it also
 * defines NALLOC_NO_PROCESS_HEAP, the core has no process heap and takes no
 * getenv, strtoull, strchr or pthread_atfork.
 *
 * The clock times the retention delay and nothing else: a count of
 * milliseconds that never goes back, from any origin, of which the core reads
 * the low 32 bits. By default it is clock_gettime of CLOCK_MONOTONIC_COARSE.
 * NALLOC_CLOCK names a function `uint64_t (void)` of the program's that
 * returns that count instead; with NALLOC_NO_CLOCK there is none, and time
 * stands still (heap.h, heap_retain).
 */
#ifdef NALLOC_SYSTEM
#include NALLOC_SYSTEM
#else
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#endif

#pragma GCC visibility push(hidden)

/* A heap is one reserved region of 64-KiB blocks. A span is a run of blocks
 * holding slots of one size class, owned by one thread; a large allocation is
 * a run of blocks of its own. route maps a block to its span, desc holds the
 * span descriptors and bits marks blocks in use. */
enum { SHIFT = 16, BLOCK = 1 << SHIFT, CHUNK = 32 }; /* CHUNK: a huge page */
/* Blocks a heap uses before dense memory asks for huge pages: below, a mostly
 * empty huge page would be much of the process. */
enum { DENSE_AFTER = 128 };

/* Keys 0..CLASSES-1 are strides: multiples of 16 through 128, then four per
 * power of two up to MAX_FIXED. Larger requests are large runs. */
enum { CLASSES = 56, LARGE = CLASSES, MAX_FIXED = 512 << 10 };

/* Strides from BIG up have at most 64 slots per span: one word of bits. */
enum { SMALL = 19 };
/* Tunables. ROW: a class's recycled slots to begin with, DEEPEST the most a
 * class below BIG comes to hold, and ROWBYTES the most bytes of them; GROUP:
 * spans one group covers; SWEEP: spans a pass checks; TICK: refills between
 * passes over another class; GROUPS: groups a heap has besides one per block.
 */
enum { MAIL = 32 };
#define MAIL_OPEN (UINT64_C(1) << 63)
enum { ROW = 64, DEEPEST = 1 << 18, GROUP = 64, SWEEP = 8, TICK = 8 };
enum { ROWBYTES = 1 << 22, GROUPS = 4096 };
enum { BIG = 1024, ALIGN = 1 << 30, PROCESS_SHIFT = 38, HEAP_SHIFT = 34 };

/* Milliseconds a free block stays resident, and the blocks of a large run
 * a thread keeps for the next request of its size. */
enum { DELAY = 20, CACHED_RUN = 128 };

typedef struct span {
  /* Free slots, never written into freed memory: a bit per slot in the words of
   * the heap's loc array from the span's first block, at most 64 words (a big
   * span's slots fit one), and mask has a bit per word with any set. Other
   * threads give back into the ret words, and returned has a bit per word with
   * returns. */
  uint64_t mask;
  _Atomic uint64_t returned;
  uint64_t inv;                 /* ceil(2^48 / stride) */
  uint32_t used, stride, slots; /* Slots in use, their size, and in all. */
  uint32_t sid; /* Its group and place in it: group << 6 | place. */
  uint32_t blocks : 24, cls : 7,
      ext : 1;       /* ext: has objects of several slots */
  struct span *next; /* Abandoned spans of a class. */
  _Atomic(void *) owner;
} span;
_Static_assert(sizeof(span) == 64, "one cache line per descriptor");

/* Up to GROUP spans of a thread's class, chained: their blocks, which places
 * are in use, which have words of freed slots, and which have returns from
 * other threads. Groups live in the heap, numbered from 1, so a thread giving
 * back a slot can reach the owner's group without the owner's record. */
typedef struct grp {
  uint64_t avail, occ;
  _Atomic uint64_t rpend;
  uint32_t next; /* The class's next group, 0 if none. */
  uint32_t blk[GROUP];
  /* Slots other threads give back to the group's spans: a bounded queue, many
   * writers and the owner reading. head is where the owner has read to; a cell
   * is empty when its bits are 0. */
  _Atomic uint64_t tail; /* position, MAIL_OPEN while open */
  _Atomic uint64_t head;
  struct {
    _Atomic uint64_t loc, bits;
  } cell[MAIL];
} grp;

struct nalloc_heap {
  pthread_key_t key;
  char *base, *map;
  size_t size, blocks, length, align; /* align: of the base */
  size_t split; /* Blocks from here up may be huge pages, or none if blocks. */
  _Atomic size_t hint[2],   /* Lowest block that may be free, and from split. */
      top,                  /* Blocks ever used, */
      low;                  /* and below split. */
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
  grp *grps; /* Groups, from number 1: */
  size_t gtop, gmax;
  uint32_t gfree;    /* those given back, chained, */
  atomic_flag glock; /* under this lock. */
};

/* A cell: the freed slots of one 64-slot word of a span, held by the thread
 * that owns the span, and the slots of that word in use. */
typedef struct cell {
  uint64_t m;   /* a bit per slot free in the cell */
  char *p;      /* the word's first slot; NULL if the class has no cell */
  uint64_t inv; /* of the span's stride */
  uint32_t stride,
      len; /* the slots' bytes: less than 64 slots in a last word */
} cell;

/* One thread's state in one heap. Its rows of recycled slots live in the
 * thread's slot in the reservation of stack.c, where a class that is never
 * used touches nothing. */
typedef struct thread {
  _Alignas(128) nalloc_heap
      *heap; /* aligned: a tag is its address + class, + 64 if ext */
  /* Each class's recycled slots: up to top[c], room up to end[c], the row a
   * word past a NULL word. Until a class is used its top is a word that reads
   * NULL and its end NULL. */
  void **top[CLASSES], **end[CLASSES];
  cell cel[CLASSES];
  /* Each class's first group, the group its next word comes from, and where
   * its sweep stops. */
  uint32_t gh[CLASSES], gc[CLASSES], scan[CLASSES];
  span *plain[CLASSES]; /* Big classes' unpadded spans, for aligned requests. */
  span *spare;          /* A large run kept for the next request of its size. */
  char *slot;           /* The thread's slot in the reservation. */
  char *sp[CLASSES]; /* The last slot each class could not keep on its row. */
  uint32_t fill[CLASSES]; /* Recycled slots each class had when a pass last
                             looked. */
  uint64_t emptied;       /* Classes with a span left empty. */
  uint64_t
      dry; /* Classes that ran out of recycled slots since they overflowed. */
  /* Slots of another thread's span the thread gave back and has not posted:
   * the bits and the range of their word, in a cell, and its span and number.
   */
  cell out;
  span *ps;
  uint64_t pwi;
  uint32_t tick, slows;
  bool live;
} thread;

/* A thread's slot in the reservation: the first ROW words of every class's row,
 * each after a NULL word, then DEEPEST words for each class below SMALL, then
 * the record of a heap other than the process heap. */
enum {
  ROWWORDS = (CLASSES * (ROW + 1) + SMALL * (DEEPEST + 1) + 15) / 16 * 16
};
#define STACK_RECORD (ROWWORDS * sizeof(void *))
#define STACK_BYTES ((STACK_RECORD + sizeof(thread) + 4095) & ~(size_t)4095)

extern nalloc_heap process;

/* pool.c: the blocks of a heap, taken and given back in runs. */
bool pool_claim(nalloc_heap *heap, size_t i, size_t n);
size_t pool_take(nalloc_heap *heap, size_t n, size_t align, bool huge);
void pool_give(nalloc_heap *heap, size_t i, size_t n);
void pool_purge(nalloc_heap *heap, uint32_t now);
#ifdef NALLOC_CLOCK
uint64_t NALLOC_CLOCK(void);
#endif
uint32_t pool_now(void);

/* stack.c: every thread's slot in the reservation. */
char *stack_claim(void);
void stack_release(thread *t);

/* region.c: a heap's reservation. */
bool region_boot(nalloc_heap *heap);

/* heap.c: spans and threads. */
void heap_exit(void *argument);
void heap_fork(void);
size_t heap_reap(nalloc_heap *heap);

#pragma GCC visibility pop
#endif
