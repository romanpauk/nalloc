#ifndef NALLOC_WORKLOAD_H
#define NALLOC_WORKLOAD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A C-only workload keeps C atomics out of the C++ benchmark driver. */
typedef struct na_workload na_workload;
enum na_pattern { NA_LOCAL, NA_SPARSE, NA_MIXED, NA_MISS, NA_REMOTE };
na_workload *na_workload_create(enum na_pattern pattern, uint32_t capacity,
                                uint32_t count, uint32_t batch,
                                uint32_t alignment);
int na_workload_run(na_workload *work);
void na_workload_destroy(na_workload *work);
uint32_t na_workload_metadata(const na_workload *work);

#ifdef __cplusplus
}
#endif
#endif
