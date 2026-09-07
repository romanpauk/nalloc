#ifndef NALLOC_HEAP_WORKLOAD_H
#define NALLOC_HEAP_WORKLOAD_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum na_heap_pattern {
  NA_HEAP_LOCAL,
  NA_HEAP_MIXED,
  NA_HEAP_PHASE,
  NA_HEAP_REMOTE,
  NA_HEAP_DETACH,
  NA_HEAP_COLLECT
};
enum na_heap_operation { NA_HEAP_CALLOC, NA_HEAP_ALIGNED, NA_HEAP_REALLOC };
typedef struct na_heap_work na_heap_work;
na_heap_work *na_heap_work_create(enum na_heap_pattern pattern, size_t size,
                                  uint32_t batch, int touch);
void na_heap_work_retain(na_heap_work *work, size_t bytes);
size_t na_heap_work_cached(const na_heap_work *work);
int na_heap_work_run(na_heap_work *work);
/* One sequence is allocation, optional resize, and free. argument is byte
 * alignment or the replacement size. touch writes all requested input bytes. */
int na_heap_work_api(na_heap_work *work, enum na_heap_operation operation,
                     size_t argument);
uint32_t na_heap_work_roots(const na_heap_work *work);
void na_heap_work_destroy(na_heap_work *work);
#ifdef __cplusplus
}
#endif
#endif
