#define _GNU_SOURCE
#include "heap.h"
#include "vm.h"

#include <errno.h>
#include <malloc.h>
#include <stdlib.h>

/* Inline this ABI entry without expanding every calloc/realloc caller. */
__attribute__((flatten)) void *malloc(size_t size) {
  return na_heap_alloc(NULL, size);
}

void *calloc(size_t count, size_t size) {
  return na_heap_calloc(NULL, count, size);
}

void *realloc(void *pointer, size_t size) {
  return na_heap_realloc(NULL, pointer, size);
}

void free(void *pointer) {
  if (pointer != NULL) {
    na_heap_free(NULL, pointer);
  }
}

void *aligned_alloc(size_t alignment, size_t size) {
  return na_heap_aligned_alloc(NULL, alignment, size);
}

void *memalign(size_t alignment, size_t size)
    __attribute__((alias("aligned_alloc")));
void cfree(void *pointer) __attribute__((alias("free")));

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

void *valloc(size_t size) { return aligned_alloc(na_vm_page(), size); }

void *pvalloc(size_t size) {
  size_t page = na_vm_page();
  if (page == 0 || size > SIZE_MAX - (page - 1U)) {
    errno = ENOMEM;
    return NULL;
  }
  return aligned_alloc(page, size == 0 ? page : na_round(size, page));
}

void free_sized(void *pointer, size_t size) {
  (void)size;
  free(pointer);
}

void free_aligned_sized(void *pointer, size_t alignment, size_t size) {
  (void)alignment;
  free_sized(pointer, size);
}
