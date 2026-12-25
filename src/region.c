//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

nalloc_heap process = {.delay = DELAY};

/* The groups of a heap: no more than a span's sid can name. */
static size_t region_groups(size_t blocks) {
  size_t groups = blocks + GROUPS, most = UINT32_MAX / GROUP;
  return groups < most ? groups : most;
}

/* Reserve the region: size bytes rounded up to a block, 1 MiB to 128 TiB
 * (EINVAL otherwise), or for size 0 the largest of fallback halved down to
 * 1 GiB that maps. The map starts with room for a heap's struct, then the
 * metadata. The base is aligned to the largest power of two up to 1 GiB that
 * fits in the size. The heap header and bitmap must be usable from creation. */
static bool region_reserve(nalloc_heap *heap, size_t size, size_t fallback) {
  if (size != 0 && (size < (1 << 20) || size > (size_t)1 << 47)) {
    errno = EINVAL;
    return false;
  }
  size = (size + BLOCK - 1) & ~(size_t)(BLOCK - 1);
  size_t least = size != 0 ? size : ALIGN;
  int saved = errno;
  for (size = size != 0 ? size : fallback; heap->base == NULL && size >= least;
       size /= 2) {
    size_t blocks = size >> SHIFT, align = ALIGN;
    while (align > size) {
      align /= 2;
    }
    /* The struct's size is a multiple of its 64-byte alignment: the arrays
     * after it start on lines of their own. */
    size_t meta =
        sizeof *heap +
        blocks * (sizeof(span *) + 8 + sizeof(span) + 1024 + sizeof(uint32_t)) +
        (blocks + 63) / 64 * sizeof(uint64_t) + (blocks + GROUPS) * sizeof(grp);
    heap->length = meta + size + align;
    if ((heap->map = mem_reserve(heap->length)) == NULL) {
      continue;
    }
    heap->route = (span **)(heap->map + sizeof *heap);
    heap->tag = (_Atomic uint64_t *)(heap->route + blocks);
    heap->desc = (span *)(heap->tag + blocks);
    heap->ret = (_Atomic uint64_t *)(heap->desc + blocks);
    heap->loc = (uint64_t *)(heap->ret + blocks * 64);
    heap->bits = (_Atomic uint64_t *)(heap->loc + blocks * 64);
#if NEEDS_EXPLICIT_COMMIT
    if (!mem_commit(heap->map, sizeof *heap) ||
        !mem_commit((void *)heap->bits,
                    (blocks + 63) / 64 * sizeof(uint64_t))) {
      mem_release(heap->map, heap->length);
      errno = ENOMEM;
      return false;
    }
#endif
    heap->grps = (grp *)(heap->bits + (blocks + 63) / 64);
    /* Last: with an odd count of blocks it would misalign what follows. */
    heap->freed = (_Atomic uint32_t *)(heap->grps + blocks + GROUPS);
    heap->gmax = region_groups(blocks);
    heap->blocks = blocks;
    heap->size = size;
    heap->align = align;
    heap->base = (char *)(((uintptr_t)heap->map + meta + align - 1) &
                          ~(uintptr_t)(align - 1));
    /* Past a sixteenth, between 64 MiB and 4 GiB, blocks ask for huge pages;
     * a heap with fewer than four huge pages left has none. */
    size_t small = blocks / 16 < 1024    ? 1024
                   : blocks / 16 > 65536 ? 65536
                                         : blocks / 16 & ~(size_t)(CHUNK - 1);
    size_t split =
        small + 4 * CHUNK <= blocks && SPLIT_DENSE_REGION ? small : blocks;
    heap->hint[1] = split;
    heap->split = split;
    if (heap->split < blocks) {
      mem_advise_huge(heap->base + (heap->split << SHIFT),
                      (blocks - heap->split) << SHIFT);
    }
  }
  errno = heap->base != NULL ? saved : errno; /* failed maps and advice */
  int err = heap->base != NULL ? thread_key_create(&heap->key, heap_exit) : 0;
  if (err != 0) {
    mem_release(heap->map, heap->length);
    heap->base = NULL;
    errno = err;
  }
  return heap->base != NULL;
}

/* NALLOC_HEAP_SIZE sizes the process heap: bytes, with an optional K, M, G or
 * T suffix for powers of 1024. */
static void region_boot_process(void) {
  const char *text = getenv("NALLOC_HEAP_SIZE"), *units = "KMGT", *unit;
  char *end = NULL;
  size_t size = text != NULL ? strtoull(text, &end, 10) : 0;
  if (size != 0 && *end != '\0' && (unit = strchr(units, *end)) != NULL) {
    unsigned shift = (unsigned)(unit - units + 1) * 10;
    size = size <= SIZE_MAX >> shift ? size << shift : SIZE_MAX;
  }
  region_reserve(&process, size, (size_t)1 << PROCESS_SHIFT);
#ifdef NALLOC_WINDOWS_DLL
  atomic_store_explicit(&process_ready, process.base != NULL,
                        memory_order_release);
#endif
}

/* The process heap is reserved by its first allocation. */
bool region_boot(nalloc_heap *heap) {
  static thread_once_t once = THREAD_ONCE_INIT;
  if (heap == &process) {
    thread_once(&once, region_boot_process);
  }
  return heap->base != NULL;
}

/* A failed map sets ENOMEM, a missing thread-specific key EAGAIN. The heap
 * is filled on the stack, then copied to the start of its map: none of its
 * fields points into itself. */
nalloc_heap *nalloc_heap_create(size_t size) {
  nalloc_heap heap = {.delay = DELAY};
  return region_reserve(&heap, size, (size_t)1 << HEAP_SHIFT)
             ? memcpy(heap.map, &heap, sizeof heap)
             : NULL;
}

bool nalloc_heap_destroy(nalloc_heap *heap) {
  if (atomic_load_explicit(&heap->threads, memory_order_acquire) != 0) {
    errno = EBUSY;
    return false;
  }
  thread_key_delete(heap->key);
  mem_release(heap->map, heap->length); /* the map holds the struct */
  return true;
}
