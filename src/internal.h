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
#ifdef _WIN32
#if !defined(_M_X64) && !defined(_M_ARM64)
#error Windows requires x86-64 or ARM64
#endif
#include <errno.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <sys/mman.h>
#include <time.h>
#endif

#ifdef _WIN32
/* MSVC's cl: the GCC extensions the source uses, in its terms. */
#include <intrin.h>
#pragma warning(disable : 4068) /* the GCC pragmas */
#define __attribute__(x) MSVC_ATTRIBUTE x
#define MSVC_ATTRIBUTE(x) MSVC_##x
#define MSVC_noinline __declspec(noinline)
#define MSVC_always_inline __forceinline
#define MSVC_cold
#define __asm__(...) /* a register barrier: none */
#define __builtin_expect(x, v) (x)
#define __builtin_unreachable() __assume(0)
#define __builtin_popcountll(x) ((int)__popcnt64(x))
#define __builtin_ctzll(x) msvc_ctz(x)
#define __builtin_clzll(x) (63 ^ msvc_bsr(x))
#define __builtin_mul_overflow(a, b, product) msvc_mul(a, b, product)
static __forceinline int msvc_ctz(uint64_t x) {
  unsigned long i;
  _BitScanForward64(&i, x);
  return (int)i;
}
static __forceinline int msvc_bsr(uint64_t x) {
  unsigned long i;
  _BitScanReverse64(&i, x);
  return (int)i;
}
static __forceinline bool msvc_mul(size_t a, size_t b, size_t *product) {
#ifdef _M_ARM64
  *product = a * b;
  return __umulh(a, b) != 0;
#else
  uint64_t high;
  *product = _umul128(a, b, &high);
  return high != 0;
#endif
}
/* Relaxed loads and stores of words that other threads read: plain moves. */
#define __ATOMIC_RELAXED 0
#define __atomic_load_n(p, order)                                              \
  _Generic(*(p), uint64_t: msvc_load64, uint32_t: msvc_load32)(p)
#define __atomic_store_n(p, v, order)                                          \
  _Generic(*(p), uint64_t: msvc_store64, uint32_t: msvc_store32)(p, v)
static __forceinline uint64_t msvc_load64(const volatile uint64_t *p) {
  return (uint64_t)__iso_volatile_load64((const volatile int64_t *)p);
}
static __forceinline uint32_t msvc_load32(const volatile uint32_t *p) {
  return (uint32_t)__iso_volatile_load32((const volatile int32_t *)p);
}
static __forceinline void msvc_store64(volatile uint64_t *p, uint64_t v) {
  __iso_volatile_store64((volatile int64_t *)p, (int64_t)v);
}
static __forceinline void msvc_store32(volatile uint32_t *p, uint32_t v) {
  __iso_volatile_store32((volatile int32_t *)p, (int32_t)v);
}
#endif

#pragma GCC visibility push(hidden)

/* The system. os_reserve maps address space that nothing commits; os_commit
 * makes a range of it usable, false if it cannot, which POSIX systems do at
 * first touch and Windows before it (OS_COMMITS). os_decommit gives pages
 * back, 0 if it did, and they read zero when touched or committed again:
 * calloc writes no block marked clean. os_discard gives back pages that stay
 * usable and whose contents do not matter. MADV_DONTNEED zeroes private
 * anonymous pages only on Linux; elsewhere madvise may keep them, and a fresh
 * mapping replaces them. Only Linux takes huge-page advice. PAGE: the page
 * size, which every range given back is cut to. */
#ifdef __linux__
#define os_huge(p, n) madvise(p, n, MADV_HUGEPAGE)
#define os_small(p, n) madvise(p, n, MADV_NOHUGEPAGE)
#else
#define os_huge(p, n) ((void)0)
#define os_small(p, n) ((void)0)
#endif
int os_decommit(void *p, size_t n); /* in pool.c, errno left alone */
#ifdef _WIN32
enum { OS_COMMITS = 1, PAGE = 4096 };
#define os_commit(p, n) (VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE) != NULL)
#define os_discard(p, n) DiscardVirtualMemory(p, n)
#define os_release(p, n) VirtualFree(p, 0, MEM_RELEASE)
#define os_ms GetTickCount64

/* NULL and ENOMEM if the reservation fails. */
static inline void *os_reserve(size_t n) {
  void *p = VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_READWRITE);
  if (p == NULL) {
    errno = ENOMEM;
  }
  return p;
}

/* A thread's key: a fiber-local slot, whose callback runs at thread exit. */
typedef DWORD os_key_t;
typedef INIT_ONCE os_once_t;
#define OS_ONCE_INIT INIT_ONCE_STATIC_INIT
#define os_key_delete FlsFree
#define os_get FlsGetValue
#define os_set FlsSetValue
static inline BOOL CALLBACK os_run(INIT_ONCE *once, void *run, void **out) {
  (void)once, (void)out;
  (*(void (**)(void))run)();
  return TRUE;
}
#define os_once(once, run)                                                     \
  InitOnceExecuteOnce(once, os_run, &(void (*)(void)){run}, NULL)

/* At process exit the other threads have been ended wherever they were, and an
 * exit could wait for one of them: then the thread leaves what it holds. */
void heap_exit(void *argument);
static inline void WINAPI os_exit(void *t) {
  BOOLEAN(WINAPI * ending)(void) =
      (BOOLEAN(WINAPI *)(void))(void (*)(void))GetProcAddress(
          GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress");
  if (ending == NULL || !ending()) {
    heap_exit(t);
  }
}

/* EAGAIN if no slot is left. The callback is in the module that holds nalloc,
 * which stays loaded from then on. */
static inline int os_key_create(os_key_t *key, void (*callback)(void *)) {
  HMODULE self;
  (void)callback;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_PIN,
                          (LPCWSTR)(uintptr_t)os_exit, &self)) {
    return EAGAIN;
  }
  return (*key = FlsAlloc(os_exit)) == FLS_OUT_OF_INDEXES ? EAGAIN : 0;
}
#else
enum { OS_COMMITS = 0 };
/* Elsewhere madvise may leave the pages resident. */
#define os_discard os_decommit
#define os_release(p, n) munmap(p, n)
#define os_atfork(child) pthread_atfork(NULL, NULL, child)
static inline bool os_commit(void *p, size_t n) {
  return (void)p, (void)n, true;
}
typedef pthread_key_t os_key_t;
typedef pthread_once_t os_once_t;
#define OS_ONCE_INIT PTHREAD_ONCE_INIT
#define os_once pthread_once
#define os_key_create pthread_key_create
#define os_key_delete pthread_key_delete
#define os_get pthread_getspecific
#define os_set pthread_setspecific
#ifndef CLOCK_MONOTONIC_COARSE /* macOS has none */
#define CLOCK_MONOTONIC_COARSE CLOCK_MONOTONIC
#endif
#ifndef MAP_NORESERVE /* FreeBSD's mappings reserve no swap anyway */
#define MAP_NORESERVE 0
#endif
#if defined(__APPLE__) && defined(__aarch64__)
enum { PAGE = 16384 };
#else
enum { PAGE = 4096 };
#endif

/* n bytes of address space on small pages, untouched until used; NULL if the
 * map fails. */
static inline void *os_reserve(size_t n) {
  void *p = mmap(NULL, n, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  return p == MAP_FAILED ? NULL : (os_small(p, n), p);
}

/* Milliseconds of a clock that never goes back, a coarse one where it is. */
static inline uint64_t os_ms(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC_COARSE, &now);
  return (uint64_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}
#endif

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
  os_key_t key;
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
enum { DEEPAREA = DEEPEST + PAGE / sizeof(void *) };
#define STACK_DEEP                                                             \
  ((sizeof(thread) + CLASSES * sizeof(lane) + PAGE - 1) & ~(size_t)(PAGE - 1))
#define STACK_BYTES (STACK_DEEP + SMALL * DEEPAREA * sizeof(void *))

extern nalloc_heap process;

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
