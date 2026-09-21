#define _GNU_SOURCE
#include "heap.h"

#include <errno.h>
#include <malloc.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

/* Inline the process heap's fast paths into their ABI entries. */
__attribute__((flatten)) void *malloc(size_t size) {
  return na_heap_alloc(NULL, size);
}

__attribute__((flatten)) void free(void *pointer) {
  na_heap_free(NULL, pointer);
}

void *calloc(size_t count, size_t size) {
  return na_heap_calloc(NULL, count, size);
}

void *realloc(void *pointer, size_t size) {
  return na_heap_realloc(NULL, pointer, size);
}

void *aligned_alloc(size_t alignment, size_t size) {
  return na_heap_aligned_alloc(NULL, alignment, size);
}

void *memalign(size_t alignment, size_t size)
    __attribute__((alias("aligned_alloc")));
void cfree(void *pointer) { free(pointer); }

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

size_t malloc_usable_size(void *pointer) {
  return na_heap_usable_size(NULL, pointer);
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

void free_sized(void *pointer, size_t size) {
  (void)size;
  free(pointer);
}

void free_aligned_sized(void *pointer, size_t alignment, size_t size) {
  (void)alignment;
  (void)size;
  free(pointer);
}
