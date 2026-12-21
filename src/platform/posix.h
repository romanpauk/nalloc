//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include <pthread.h>
#include <sys/mman.h>
#include <time.h>

#define OS_COMMITS 0
#define OS_FORKS 1
enum { OS_SPLIT = 1, OS_EARLY_KEY = 0 };
#ifndef os_huge
#define os_huge(p, n) ((void)0)
#define os_small(p, n) ((void)0)
#endif
#ifndef os_decommit_pages
#define os_decommit_pages(p, n)                                                \
  (mmap(p, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1,  \
        0) == MAP_FAILED)
#endif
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
/* Registration publishes the record before setting a key that may allocate. */
#define os_set(key, value) (pthread_setspecific(key, value), true)
#ifndef CLOCK_MONOTONIC_COARSE /* macOS has none */
#define CLOCK_MONOTONIC_COARSE CLOCK_MONOTONIC
#endif
#ifndef MAP_NORESERVE /* FreeBSD's mappings reserve no swap anyway */
#define MAP_NORESERVE 0
#endif
/* n bytes of address space on small pages, untouched until used; NULL if the
 * map fails. */
static inline void *os_reserve(size_t n) {
  void *p = mmap(NULL, n, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  return p == MAP_FAILED ? NULL : (os_small(p, n), p);
}

/* Milliseconds of a clock that never goes back, a coarse one where it is. */
static inline uint64_t os_time(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC_COARSE, &now);
  return (uint64_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}
