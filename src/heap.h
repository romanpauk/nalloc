#ifndef NALLOC_HEAP_H
#define NALLOC_HEAP_H
#include <stdbool.h>
#include <stddef.h>

/* Internal sized allocation/unsized return API, not the malloc ABI. A heap is
 * one address-space reservation; NULL selects the process heap, which is
 * created on first use and lives until exit. Every other heap comes from
 * na_heap_create. Allocations are 16-byte aligned; a zero request gets the
 * smallest slot. Free takes a live allocation start of the same heap, exactly
 * once, or NULL, from any thread. Threads register with a heap on first
 * allocation and, at exit or detach, return their empty spans and abandon the
 * rest for another thread of the heap to adopt. Failures set ENOMEM. */
typedef struct na_heap na_heap;

/* An explicit heap reserves 16 GiB of address space and no memory. Returns NULL
 * and sets ENOMEM if the reservation fails. */
na_heap *na_heap_create(void);
/* Unmaps the heap and everything in it. EBUSY, and the heap stays usable, while
 * a thread is still registered: detach or exit first. */
bool na_heap_destroy(na_heap *heap);
void *na_heap_alloc(na_heap *heap, size_t size);
/* Alignment must be a nonzero power of two (EINVAL otherwise) and at most 1 GiB
 * (ENOMEM). */
void *na_heap_aligned_alloc(na_heap *heap, size_t alignment, size_t size);
/* Checks count*size and zeros exactly that many bytes. */
void *na_heap_calloc(na_heap *heap, size_t count, size_t size);
/* NULL behaves like alloc. A live pointer with zero size is freed and returns
 * NULL. A request that fits the current capacity keeps the pointer, including
 * on shrink; a failed move leaves the original intact. */
void *na_heap_realloc(na_heap *heap, void *pointer, size_t size);
/* Capacity of a live allocation start; zero for NULL. */
size_t na_heap_usable_size(na_heap *heap, const void *pointer);
void na_heap_free(na_heap *heap, void *pointer);
/* Returns this thread's cached slots and empty spans and adopts abandoned
 * spans; other threads keep theirs. */
void na_heap_collect(na_heap *heap);
/* Collects, sets how long a free block stays resident before it is given back
 * to the system (SIZE_MAX: forever; the default is 100 ms) and gives back the
 * blocks already free for that long now. Blocks that outlive the delay are
 * given back by a later free, not by a timer. */
void na_heap_retain(na_heap *heap, size_t milliseconds);
/* Unregisters this thread from the heap, as thread exit does. */
bool na_heap_detach(na_heap *heap);

#endif
