#ifndef NALLOC_HEAP_H
#define NALLOC_HEAP_H
#include <stdbool.h>
#include <stddef.h>

/* Internal sized allocation/unsized return API, not the malloc ABI. A heap is
 * one address-space reservation; NULL selects the process heap, which is
 * created on first use and lives until exit. Every other heap comes from
 * heap_create. Allocations are 16-byte aligned; a zero request gets the
 * smallest slot. Free takes a live allocation start of the same heap, exactly
 * once, or NULL, from any thread. Threads register with a heap on first
 * allocation and, at exit or detach, return their empty spans and abandon the
 * rest for another thread of the heap to adopt. Failures set ENOMEM. */
typedef struct nalloc_heap nalloc_heap;

/* A heap reserves size bytes of address space, rounded up to 64 KiB, and no
 * memory; it never holds more than that. Size 0 reserves 16 GiB, or less if
 * that fails. Sizes below 1 MiB or above 128 TiB set EINVAL; a failed
 * reservation sets ENOMEM. The process heap takes its size from the
 * NALLOC_HEAP_SIZE environment variable (bytes, or a K, M, G or T suffix);
 * unset, it reserves 256 GiB, or less if that fails. */
nalloc_heap *heap_create(size_t size);
/* Unmaps the heap and everything in it. EBUSY, and the heap stays usable, while
 * a thread is still registered: detach or exit first. */
bool heap_destroy(nalloc_heap *heap);
void *heap_alloc(nalloc_heap *heap, size_t size);
/* Alignment must be a nonzero power of two (EINVAL otherwise) and at most 1 GiB
 * and the heap's size (ENOMEM). */
void *heap_aligned_alloc(nalloc_heap *heap, size_t alignment, size_t size);
/* Checks count*size and zeros exactly that many bytes. */
void *heap_calloc(nalloc_heap *heap, size_t count, size_t size);
/* NULL behaves like alloc. A live pointer with zero size is freed and returns
 * NULL. A request that fits the current capacity keeps the pointer, including
 * on shrink; a failed move leaves the original intact. */
void *heap_realloc(nalloc_heap *heap, void *pointer, size_t size);
/* Capacity of a live allocation start; zero for NULL. */
size_t heap_usable_size(nalloc_heap *heap, const void *pointer);
void heap_free(nalloc_heap *heap, void *pointer);
/* Returns this thread's cached slots and empty spans and adopts abandoned
 * spans; other threads keep theirs. */
void heap_collect(nalloc_heap *heap);
/* Collects, sets how long a free block stays resident before it is given back
 * to the system (SIZE_MAX: forever; the default is 20 ms) and gives back the
 * blocks already free for that long now. Blocks that outlive the delay are
 * given back by a later free, not by a timer. A core built without a clock
 * (NALLOC_NO_CLOCK) sees no time pass, so a block outlives only a delay of 0:
 * free blocks are given back by heap_retain(0) and each free after it, and by
 * a thread that exits with many, and otherwise stay. */
void heap_retain(nalloc_heap *heap, size_t milliseconds);
/* Unregisters this thread from the heap, as thread exit does. */
bool heap_detach(nalloc_heap *heap);

#endif
