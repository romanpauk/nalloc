//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#ifndef NALLOC_NALLOC_H
#define NALLOC_NALLOC_H
#include <stdbool.h>
#include <stddef.h>

/* The explicit-heap API, not the malloc ABI. A heap is one address-space
 * reservation; NULL selects the process heap, which is created on first use
 * and lives until exit. Every other heap comes from nalloc_heap_create.
 * Allocations are 16-byte aligned; a zero request gets the smallest slot. Free
 * takes a live allocation start of the same heap, exactly once, or NULL, from
 * any thread. Threads register with a heap on first allocation and, at exit or
 * detach, return their empty spans and abandon the rest for another thread of
 * the heap to adopt. Failures set ENOMEM. */
typedef struct nalloc_heap nalloc_heap;

/* A heap reserves size bytes of address space, rounded up to 64 KiB, and no
 * memory; it never holds more than that. Size 0 reserves 16 GiB, or less if
 * that fails. Sizes below 1 MiB or above 128 TiB set EINVAL; a failed
 * reservation sets ENOMEM. Each heap takes one thread-specific key, of the
 * PTHREAD_KEYS_MAX the whole process shares; with none left, create sets
 * EAGAIN. The process heap takes its size from the NALLOC_HEAP_SIZE environment
 * variable (bytes, or a K, M, G or T suffix); unset, it reserves 256 GiB, or
 * less if that fails. */
nalloc_heap *nalloc_heap_create(size_t size);
/* Unmaps the heap and everything in it. EBUSY, and the heap stays usable, while
 * a thread is still registered: detach or exit first. */
bool nalloc_heap_destroy(nalloc_heap *heap);
void *nalloc_heap_alloc(nalloc_heap *heap, size_t size);
/* Alignment must be a nonzero power of two (EINVAL otherwise) and at most 1 GiB
 * and the heap's size (ENOMEM). */
void *nalloc_heap_aligned_alloc(nalloc_heap *heap, size_t alignment,
                                size_t size);
/* Checks count*size and zeros exactly that many bytes. */
void *nalloc_heap_calloc(nalloc_heap *heap, size_t count, size_t size);
/* NULL behaves like alloc; size zero frees a live pointer and returns NULL. A
 * request that fits the capacity keeps the pointer, unless it shrinks below a
 * quarter of it by 1 KiB or more; a failed move leaves the original intact. */
void *nalloc_heap_realloc(nalloc_heap *heap, void *pointer, size_t size);
/* Capacity of a live allocation start; zero for NULL. */
size_t nalloc_heap_usable_size(nalloc_heap *heap, const void *pointer);
void nalloc_heap_free(nalloc_heap *heap, void *pointer);
/* Returns this thread's cached slots and empty spans and adopts abandoned
 * spans; other threads keep theirs. */
void nalloc_heap_collect(nalloc_heap *heap);
/* Collects, sets how long a free block stays resident before it is given back
 * to the system (SIZE_MAX: forever; the default is 20 ms) and gives back the
 * blocks already free for that long now. Blocks that outlive the delay are
 * given back by a later free, not by a timer. */
void nalloc_heap_retain(nalloc_heap *heap, size_t milliseconds);
/* Unregisters this thread from the heap, as thread exit does. ENOMEM if the
 * system cannot clear the thread-specific registration on Windows. */
bool nalloc_heap_detach(nalloc_heap *heap);
/* Frees every allocation of the heap at once; the heap keeps its reservation
 * and the caller stays registered. EBUSY, and the heap stays unchanged, while
 * another thread is registered: it detaches or exits first. The memory that was
 * in use is free as if freed now, and stays resident for the retain delay. The
 * process heap (NULL) sets EINVAL. */
bool nalloc_heap_reset(nalloc_heap *heap);

#endif
