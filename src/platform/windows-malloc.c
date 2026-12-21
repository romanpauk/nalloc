//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include <nalloc/nalloc.h>

#include <errno.h>
#include <malloc.h>
#include <stdlib.h>

/* In the static release CRT, the public entries and CRT internals use the
 * same heap through these functions. This keeps the CRT's aligned allocation
 * and C++ operators on the process heap as well. */
void *_malloc_base(size_t size) { return nalloc_heap_alloc(NULL, size); }

void *_calloc_base(size_t count, size_t size) {
  return nalloc_heap_calloc(NULL, count, size);
}

void *_realloc_base(void *pointer, size_t size) {
  return nalloc_heap_realloc(NULL, pointer, size);
}

void _free_base(void *pointer) { nalloc_heap_free(NULL, pointer); }

size_t _msize_base(void *pointer) {
  if (pointer == NULL) {
    _invalid_parameter_noinfo();
    errno = EINVAL;
    return (size_t)-1;
  }
  return nalloc_heap_usable_size(NULL, pointer);
}

void *_expand_base(void *pointer, size_t size) {
  if (pointer == NULL) {
    _invalid_parameter_noinfo();
    errno = EINVAL;
    return NULL;
  }
  if (size <= nalloc_heap_usable_size(NULL, pointer)) {
    return pointer;
  }
  errno = ENOMEM;
  return NULL;
}

void *malloc(size_t size) { return _malloc_base(size); }
void *calloc(size_t count, size_t size) { return _calloc_base(count, size); }
void *realloc(void *pointer, size_t size) {
  return _realloc_base(pointer, size);
}
void free(void *pointer) { _free_base(pointer); }
size_t _msize(void *pointer) { return _msize_base(pointer); }
void *_expand(void *pointer, size_t size) {
  return _expand_base(pointer, size);
}
