#ifndef NALLOC_HEAP_H
#define NALLOC_HEAP_H
#include "pages.h"
#include <pthread.h>

/* Internal sized allocation/unsized return API, not the malloc ABI.
 * Initialize explicit heaps once and keep them at a stable address. Allocations
 * are 16-byte aligned; zero requests one minimum slot. Free requires a live
 * allocation start from this heap, exactly once, or NULL. Alloc leaves payload
 * untouched. Threads register lazily and abandon live spans automatically at
 * pthread exit. Detach releases this thread's record early. Destroy requires
 * all threads detached/exited and no concurrent calls; EBUSY leaves the heap
 * usable. Backing is retained by default; configure a budget with retain below.
 */
typedef struct {
  na_pool pool;
  _Atomic(struct na_threads *) threads;
  pthread_key_t key;
} na_heap;

bool na_heap_init(na_heap *heap, bool huge);
/* A NULL heap for allocation, return or size queries selects the process
 * context. Heap administration still requires an explicitly initialized heap.
 * An exhausted context reaches the slow path, which initializes the process
 * heap if needed. Querying the process heap does not initialize it; it lives
 * until exit. */
na_heap *na_heap_default(void);
void *na_heap_alloc(na_heap *heap, size_t size);
/* Allocation failures set ENOMEM. Zero bytes requests a minimum allocation.
 * Aligned allocation accepts any size and a nonzero power-of-two alignment;
 * invalid alignment sets EINVAL. Alignment beyond UINT32_MAX native pages
 * cannot be represented and fails with ENOMEM before registering a thread. */
void *na_heap_aligned_alloc(na_heap *heap, size_t alignment, size_t size);
/* Checks count*size and zeros exactly that many bytes. */
void *na_heap_calloc(na_heap *heap, size_t count, size_t size);
/* NULL behaves like alloc, including at size zero. A live pointer with zero
 * size is freed and returns NULL without changing errno. Other failures keep
 * the original allocation intact. Capacity-fitting requests keep the pointer
 * and capacity, including on shrink; moving preserves only 16-byte alignment.
 */
void *na_heap_realloc(na_heap *heap, void *pointer, size_t size);
/* Live allocation start or NULL; no registration or ownership change.
 * A NULL heap selects the process heap. */
size_t na_heap_usable_size(const na_heap *heap, const void *pointer);
/* Preserves errno. A NULL heap selects the process heap for a live pointer. */
void na_heap_free(na_heap *heap, void *pointer);
/* Collect this thread's empty spans and abandoned returns; no registration.
 * Other active owners keep their spans. Concurrent allocator calls are safe. */
void na_heap_collect(na_heap *heap);
/* Configure only while allocator calls are quiescent. Collects first, then
 * budgets reusable payload backing (not RSS). SIZE_MAX restores retain-all. */
void na_heap_retain(na_heap *heap, size_t bytes);
bool na_heap_detach(na_heap *heap);
bool na_heap_destroy(na_heap *heap);
#endif
