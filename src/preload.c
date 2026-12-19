//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#define _GNU_SOURCE
#include <nalloc/nalloc.h>

#include <dlfcn.h>
#include <errno.h>
#include <malloc.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

/* Inline the process heap's fast paths into their ABI entries. */
__attribute__((flatten)) void *malloc(size_t size) {
  return nalloc_heap_alloc(NULL, size);
}

__attribute__((flatten)) void free(void *pointer) {
  nalloc_heap_free(NULL, pointer);
}

void *calloc(size_t count, size_t size) {
  return nalloc_heap_calloc(NULL, count, size);
}

void *realloc(void *pointer, size_t size) {
  return nalloc_heap_realloc(NULL, pointer, size);
}

void *aligned_alloc(size_t alignment, size_t size) {
  return nalloc_heap_aligned_alloc(NULL, alignment, size);
}

void *memalign(size_t alignment, size_t size)
    __attribute__((alias("aligned_alloc")));
void cfree(void *pointer) __attribute__((alias("free"), leaf, nothrow));

int posix_memalign(void **result, size_t alignment, size_t size) {
  if (alignment < sizeof(void *) || (alignment & (alignment - 1U)) != 0) {
    return EINVAL;
  }
  int saved = errno;
  void *pointer = aligned_alloc(alignment, size);
  int error = pointer == NULL ? ENOMEM : 0;
  errno = saved;
  if (pointer != NULL) {
    *result = pointer;
  }
  return error;
}

/* glibc declares the pointer without const, FreeBSD with it. */
size_t usable_size(const void *pointer) __asm__("malloc_usable_size");
size_t usable_size(const void *pointer) {
  return nalloc_heap_usable_size(NULL, pointer);
}

void *valloc(size_t size) {
  return aligned_alloc((size_t)sysconf(_SC_PAGESIZE), size);
}

void *pvalloc(size_t size) {
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  if (size > SIZE_MAX - (page - 1U)) {
    errno = ENOMEM;
    return NULL;
  }
  return aligned_alloc(page,
                       size == 0 ? page : (size + page - 1U) & ~(page - 1U));
}

/* The sizes are not needed: aliases of free, which ignores extra arguments. */
void free_sized(void *pointer, size_t size) __attribute__((alias("free")));
void free_aligned_sized(void *pointer, size_t alignment, size_t size)
    __attribute__((alias("free")));

/* C++ new and delete go straight to the same fast paths, without the C++
 * library's wrappers. When an allocation fails, the library's operator runs the
 * new handler and throws. Array forms and sized delete are the same code. */
static __attribute__((noinline, cold)) void *new_failed(size_t size) {
  void *(*next)(size_t) = NULL;
  *(void **)&next = dlsym(RTLD_NEXT, "_Znwm");
  return next(size);
}

void *new_scalar(size_t size) __asm__("_Znwm");
__attribute__((flatten)) void *new_scalar(size_t size) {
  void *pointer = nalloc_heap_alloc(NULL, size);
  return pointer != NULL ? pointer : new_failed(size);
}

void delete_scalar(void *pointer) __asm__("_ZdlPv")
    __attribute__((alias("free"), leaf, nothrow));

void *new_array(size_t size) __asm__("_Znam") __attribute__((alias("_Znwm")));
void delete_array(void *pointer) __asm__("_ZdaPv")
    __attribute__((alias("_ZdlPv"), leaf, nothrow));
void delete_scalar_sized(void *pointer) __asm__("_ZdlPvm")
    __attribute__((alias("_ZdlPv"), leaf, nothrow));
void delete_array_sized(void *pointer) __asm__("_ZdaPvm")
    __attribute__((alias("_ZdlPv"), leaf, nothrow));
