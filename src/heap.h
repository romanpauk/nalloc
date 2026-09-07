#ifndef NALLOC_HEAP_H
#define NALLOC_HEAP_H
#include "pages.h"
#include <pthread.h>

/* Internal sized allocation/unsized return API, not the malloc ABI.
 * Initialize once before use; keep the heap at a stable address. Allocations
 * are 16-byte aligned; zero requests one minimum slot. Free requires a live
 * allocation start from this heap, exactly once, or NULL. Payload is untouched.
 * Threads register lazily and abandon live spans automatically at pthread exit.
 * Detach releases this thread's record early. Destroy requires all threads
 * detached/exited and no concurrent calls; EBUSY leaves the heap usable.
 * Backing is retained by default; configure a budget with retain below. */
typedef struct {
  na_pool pool;
  _Atomic(struct na_threads *) threads;
  pthread_key_t key;
} na_heap;

bool na_heap_init(na_heap *heap, bool huge);
void *na_heap_alloc(na_heap *heap, size_t size);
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
