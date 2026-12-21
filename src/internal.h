//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#ifndef NALLOC_INTERNAL_H
#define NALLOC_INTERNAL_H
#define _GNU_SOURCE
#include <nalloc/nalloc.h>

#include <stdatomic.h>
#include <stdint.h>
#if defined(_WIN32)
#include "platform/windows.h"
#elif defined(__linux__)
#include "platform/linux.h"
#elif defined(__APPLE__)
#include "platform/macos.h"
#elif defined(__FreeBSD__)
#include "platform/freebsd.h"
#endif

#pragma GCC visibility push(hidden)

/* The system. mem_reserve maps address space that nothing commits; mem_commit
 * makes a range of it usable, false if it cannot, which POSIX systems do at
 * first touch and Windows before it (NEEDS_EXPLICIT_COMMIT). mem_decommit gives
 * pages back, 0 if it did, and they read zero when touched or committed again:
 * calloc writes no block marked clean. mem_discard gives back pages that stay
 * usable and whose contents do not matter. MADV_DONTNEED zeroes private
 * anonymous pages only on Linux; elsewhere madvise may keep them, and a fresh
 * mapping replaces them. Only Linux takes huge-page advice. MEM_PAGE_SIZE: the
 * page size, which every range given back is cut to. */
int mem_decommit(void *p, size_t n); /* in pool.c, errno left alone */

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
enum { MAIL = 8 };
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
  uint32_t blocks : 24, cls : 7;
  _Atomic bool ext;  /* Has objects of several slots; set by the owner alone. */
  struct span *next; /* Abandoned spans of a class. */
  _Atomic(void *) owner;
} span;
_Static_assert(sizeof(span) == 64, "one cache line per descriptor");

/* Up to GROUP spans of a thread's class, chained: their blocks, which places
 * are in use, which have words of freed slots, and which have returns from
 * other threads. Groups live in the heap, numbered from 1, so a thread giving
 * back a slot can reach the owner's group without the owner's record. */
typedef struct grp {
  _Atomic uint64_t rpend; /* kept when reused: a late poster may still set it */
  uint64_t avail, occ;
  uint32_t next; /* The class's next group, 0 if none. */
  uint32_t blk[GROUP];
  /* Slots other threads give back to the group's spans: a bounded queue, many
   * writers and the owner reading. head is where the owner has read to; a cell
   * is empty when its bits are 0. */
  _Atomic uint64_t tail; /* position, MAIL_OPEN while open; next free group */
  _Atomic uint64_t head;
  struct {
    _Atomic uint64_t loc, bits;
  } cell[MAIL];
} grp;

struct nalloc_heap {
  thread_key_t key;
  _Atomic uint32_t delay; /* Milliseconds a free block stays. */
  char *base, *map;
  size_t size, blocks, length, align; /* align: of the base */
  _Atomic uint64_t *tag; /* Per block, its span's owner's address + class. */
  span **route, *desc;
  _Atomic uint64_t *ret; /* 64 words of returned-slot bits per block. */
  uint64_t *loc;         /* 64 words of free-slot bits per block. */
  _Atomic uint64_t *bits;
  _Atomic uint32_t
      *freed;   /* When each free block was freed, in ms; 0 if clean. */
  size_t split; /* Blocks from here up may be huge pages, or none if blocks. */
  grp *grps;    /* Groups, from number 1, gmax of them. */
  /* On lines apart from what frees read: what changes at run time, and gmax. */
  _Alignas(64) _Atomic size_t threads;
  _Atomic size_t hint[2],   /* Lowest block that may be free, and from split. */
      top;                  /* Blocks ever used. */
  _Atomic uint32_t checked; /* When free blocks were last given back. */
  _Atomic(span *) orphans[CLASSES];
  size_t gmax;
  _Atomic size_t gtop;    /* Groups ever used, */
  _Atomic uint64_t gfree; /* and given back: first, changes above */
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

/* One thread's state in one heap, at the start of the thread's slot in the
 * reservation of stack.c: what the fast paths read. A lane for each class
 * follows it there, where a class that is never used touches nothing. */
typedef struct thread {
  _Alignas(128) nalloc_heap
      *heap; /* aligned: a tag is its address + class, + 64 if ext */
  /* Each class's recycled slots: up to top[c], room up to end[c], the row a
   * word past a NULL word. Until a class is used its top is a word that reads
   * NULL and its end NULL. */
  void **top[CLASSES], **end[CLASSES];
  cell cel[CLASSES];
  span *spare;      /* A large run kept for the next request of its size. */
  uint64_t emptied; /* Classes with a span left empty. */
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

/* A class's state that the fast paths do not read, and the first ROW words of
 * its row after a NULL word. Set up when the class is first used. */
typedef struct lane {
  /* The first group, the group the next word comes from, where the sweep
   * stops, and the recycled slots when a pass last looked. */
  uint32_t gh, gc, scan, fill;
  span *plain; /* A big class's unpadded span, for aligned requests. */
  char *sp;    /* The last slot the class could not keep on its row. */
  void *row[ROW + 1];
} lane;

/* A thread's slot in the reservation: its record, a lane for every class, then
 * from the next page DEEPAREA words, whole pages, for each class below SMALL:
 * giving back the pages of a deep row never reaches another class's words. */
enum { DEEPAREA = DEEPEST + MEM_PAGE_SIZE / sizeof(void *) };
#define STACK_DEEP                                                             \
  ((sizeof(thread) + CLASSES * sizeof(lane) + MEM_PAGE_SIZE - 1) &             \
   ~(size_t)(MEM_PAGE_SIZE - 1))
#define STACK_BYTES (STACK_DEEP + SMALL * DEEPAREA * sizeof(void *))

extern nalloc_heap process;
#ifdef NALLOC_WINDOWS_DLL
extern _Atomic uintptr_t process_base;
extern _Atomic size_t process_extent;
void heap_free_process(void *p, uintptr_t offset);
#endif

/* pool.c: the blocks of a heap, taken and given back in runs. */
bool pool_claim(nalloc_heap *heap, size_t i, size_t n);
size_t pool_take(nalloc_heap *heap, size_t n, size_t align, bool huge);
void pool_give(nalloc_heap *heap, size_t i, size_t n);
void pool_purge(nalloc_heap *heap, uint32_t now);
uint32_t pool_now(void);

/* stack.c: every thread's slot in the reservation. */
char *stack_claim(void);
void stack_release(thread *t);
void stack_purge(void);

/* region.c: a heap's reservation. */
bool region_boot(nalloc_heap *heap);

/* heap.c: spans and threads. */
void heap_exit(void *argument);
size_t heap_reap(nalloc_heap *heap);

#pragma GCC visibility pop
#endif
