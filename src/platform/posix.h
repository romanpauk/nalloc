//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include <pthread.h>
#include <sys/mman.h>
#include <time.h>

#define NEEDS_EXPLICIT_COMMIT 0
#define HAS_FORK 1
enum { SPLIT_DENSE_REGION = 1, SET_KEY_BEFORE_PUBLISH = 0 };
#ifndef mem_advise_huge
#define mem_advise_huge(p, n) ((void)0)
#define mem_advise_small(p, n) ((void)0)
#endif
#ifndef mem_decommit_pages
#define mem_decommit_pages(p, n)                                               \
  (mmap(p, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1,  \
        0) == MAP_FAILED)
#endif
/* Elsewhere madvise may leave the pages resident. */
#define mem_discard mem_decommit
#define mem_release(p, n) munmap(p, n)
#define thread_atfork(child) pthread_atfork(NULL, NULL, child)
static inline bool mem_commit(void *p, size_t n) {
  return (void)p, (void)n, true;
}
typedef pthread_key_t thread_key_t;
typedef pthread_once_t thread_once_t;
#define THREAD_ONCE_INIT PTHREAD_ONCE_INIT
#define thread_once pthread_once
#define thread_key_create pthread_key_create
#define thread_key_delete pthread_key_delete
#define thread_key_get pthread_getspecific
/* Registration publishes the record before setting a key that may allocate. */
#define thread_key_set(key, value) (pthread_setspecific(key, value), true)
#ifndef CLOCK_MONOTONIC_COARSE /* macOS has none */
#define CLOCK_MONOTONIC_COARSE CLOCK_MONOTONIC
#endif
#ifndef MAP_NORESERVE /* FreeBSD's mappings reserve no swap anyway */
#define MAP_NORESERVE 0
#endif
/* n bytes of address space on small pages, untouched until used; NULL if the
 * map fails. */
static inline void *mem_reserve(size_t n) {
  void *p = mmap(NULL, n, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  return p == MAP_FAILED ? NULL : (mem_advise_small(p, n), p);
}

/* Milliseconds of a clock that never goes back, a coarse one where it is. */
static inline uint64_t monotonic_ms(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC_COARSE, &now);
  return (uint64_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}
