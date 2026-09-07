#define _GNU_SOURCE
#include "heap.h"
#include "vm.h"

#include <errno.h>
#include <malloc.h>
#include <stdlib.h>

static _Atomic(na_heap *) process_heap;

/* No once-lock or constructor ordering: each contender prepares an unused,
 * guarded heap and publishes it. glibc key creation and these VM calls do not
 * allocate. The winner lives until process exit, including late destructors. */
static na_heap *instance(void) {
  na_heap *heap = atomic_load_explicit(&process_heap, memory_order_acquire);
  if (heap != NULL) {
    return heap;
  }
  size_t page = na_vm_page();
  na_heap *fresh = page == 0 ? NULL : na_vm_map(page, page, page, false);
  if (fresh == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  if (!na_heap_init(fresh, false)) {
    na_vm_unmap(fresh, page, page);
    errno = ENOMEM;
    return NULL;
  }
  if (atomic_compare_exchange_strong_explicit(&process_heap, &heap, fresh,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
    return fresh;
  }
  (void)na_heap_destroy(fresh);
  na_vm_unmap(fresh, page, page);
  return heap;
}

void *malloc(size_t size) {
  na_heap *heap = instance();
  return heap == NULL ? NULL : na_heap_alloc(heap, size);
}

void *calloc(size_t count, size_t size) {
  na_heap *heap = instance();
  return heap == NULL ? NULL : na_heap_calloc(heap, count, size);
}

void *realloc(void *pointer, size_t size) {
  na_heap *heap = instance();
  return heap == NULL ? NULL : na_heap_realloc(heap, pointer, size);
}

void free(void *pointer) {
  if (pointer != NULL) {
    na_heap_free(atomic_load_explicit(&process_heap, memory_order_acquire),
                 pointer);
  }
}

void *aligned_alloc(size_t alignment, size_t size) {
  na_heap *heap = instance();
  return heap == NULL ? NULL : na_heap_aligned_alloc(heap, alignment, size);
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
  return na_heap_usable_size(
      atomic_load_explicit(&process_heap, memory_order_acquire), pointer);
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
