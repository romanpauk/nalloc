//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "internal.h"

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#ifdef _DEBUG
#include <crtdbg.h>
#endif

_Atomic uintptr_t process_base;
_Atomic size_t process_extent;

/* Only callers that link nalloc's import library bind to these exports. The
 * DLL itself still imports the CRT so it can return CRT-owned pointers to it.
 */
static inline bool owned_offset(const void *p, uintptr_t *offset) {
  /* The zero extent rejects every pointer until the range is published. */
  size_t extent = atomic_load_explicit(&process_extent, memory_order_acquire);
  uintptr_t base = atomic_load_explicit(&process_base, memory_order_relaxed);
  *offset = (uintptr_t)p - base;
  return *offset < extent;
}

static inline bool owns(const void *p) {
  uintptr_t offset;
  return owned_offset(p, &offset);
}

void *win_malloc(size_t size) { return nalloc_heap_alloc(NULL, size); }

void *win_calloc(size_t count, size_t size) {
  return nalloc_heap_calloc(NULL, count, size);
}

void win_free(void *p) {
  uintptr_t offset;
  if (owned_offset(p, &offset)) {
    heap_free_process(p, offset);
  } else {
    free(p);
  }
}

#ifdef _DEBUG
/* The Debug CRT's operator delete calls _free_dbg. */
#pragma comment(linker, "/EXPORT:_free_dbg=win_free_dbg")
void win_free_dbg(void *p, int block_type) {
  uintptr_t offset;
  if (owned_offset(p, &offset)) {
    heap_free_process(p, offset);
  } else {
    _free_dbg(p, block_type);
  }
}
#endif

void *win_realloc(void *p, size_t size) {
  return p == NULL || owns(p) ? nalloc_heap_realloc(NULL, p, size)
                              : realloc(p, size);
}

size_t win_msize(void *p) {
  return owns(p) ? nalloc_heap_usable_size(NULL, p) : _msize(p);
}

void *win_expand(void *p, size_t size) {
  if (!owns(p)) {
    return _expand(p, size);
  }
  if (size <= nalloc_heap_usable_size(NULL, p)) {
    return p;
  }
  errno = ENOMEM;
  return NULL;
}

void *win_recalloc(void *p, size_t count, size_t size) {
  if (p == NULL) {
    return win_calloc(count, size);
  }
  if (!owns(p)) {
    return _recalloc(p, count, size);
  }
  size_t total;
  if (__builtin_mul_overflow(count, size, &total)) {
    errno = ENOMEM;
    return NULL;
  }
  size_t old = nalloc_heap_usable_size(NULL, p);
  char *moved = nalloc_heap_realloc(NULL, p, total);
  if (moved != NULL && total > old) {
    memset(moved + old, 0, total - old);
  }
  return moved;
}

void *win_aligned_malloc(size_t size, size_t align) {
  return nalloc_heap_aligned_alloc(NULL, align, size);
}

void win_aligned_free(void *p) {
  uintptr_t offset;
  if (owned_offset(p, &offset)) {
    heap_free_process(p, offset);
  } else {
    _aligned_free(p);
  }
}

size_t win_aligned_msize(void *p, size_t align, size_t offset) {
  return owns(p) ? nalloc_heap_usable_size(NULL, p)
                 : _aligned_msize(p, align, offset);
}

/* The ordinary realloc may move to a less aligned slot. */
static void *aligned_resize(void *p, size_t size, size_t align, size_t offset,
                            bool clear) {
  if (offset != 0 || align == 0 || (align & (align - 1)) != 0) {
    _invalid_parameter_noinfo();
    errno = EINVAL;
    return NULL;
  }
  if (p != NULL && size == 0) {
    nalloc_heap_free(NULL, p);
    return NULL;
  }
  size_t old = nalloc_heap_usable_size(NULL, p);
  if (p != NULL && size <= old && ((uintptr_t)p & (align - 1)) == 0) {
    return p;
  }
  char *moved = win_aligned_malloc(size, align);
  if (moved != NULL) {
    size_t copied = old < size ? old : size;
    if (copied != 0) {
      memcpy(moved, p, copied);
    }
    if (clear && copied < size) {
      memset(moved + copied, 0, size - copied);
    }
    nalloc_heap_free(NULL, p);
  }
  return moved;
}

void *win_aligned_offset_realloc(void *p, size_t size, size_t align,
                                 size_t offset) {
  return owns(p) || (p == NULL && offset == 0)
             ? aligned_resize(p, size, align, offset, false)
             : _aligned_offset_realloc(p, size, align, offset);
}

void *win_aligned_realloc(void *p, size_t size, size_t align) {
  return win_aligned_offset_realloc(p, size, align, 0);
}

void *win_aligned_offset_recalloc(void *p, size_t count, size_t size,
                                  size_t align, size_t offset) {
  if (!owns(p) && (p != NULL || offset != 0)) {
    return _aligned_offset_recalloc(p, count, size, align, offset);
  }
  size_t total;
  if (__builtin_mul_overflow(count, size, &total)) {
    errno = ENOMEM;
    return NULL;
  }
  return aligned_resize(p, total, align, offset, true);
}

void *win_aligned_recalloc(void *p, size_t count, size_t size, size_t align) {
  return win_aligned_offset_recalloc(p, count, size, align, 0);
}
