#ifndef NALLOC_NALLOC_H
#define NALLOC_NALLOC_H

#include <stddef.h>

#if defined(_WIN32)
#if defined(NALLOC_BUILD_SHARED)
#define NALLOC_API __declspec(dllexport)
#else
#define NALLOC_API __declspec(dllimport)
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define NALLOC_API __attribute__((visibility("default")))
#else
#define NALLOC_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

NALLOC_API void *nalloc_malloc(size_t size);
NALLOC_API void *nalloc_calloc(size_t count, size_t size);
NALLOC_API void *nalloc_realloc(void *pointer, size_t size);
NALLOC_API void nalloc_free(void *pointer);
NALLOC_API void *nalloc_aligned_alloc(size_t alignment, size_t size);
NALLOC_API int nalloc_posix_memalign(void **output, size_t alignment,
                                     size_t size);

/* Diagnostic boundary for separate-process tests and benchmark drivers. It
 * checks only the reserved payload window and does not inspect payload bytes.
 */
NALLOC_API int nalloc_pointer_is_owned(const void *pointer);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
