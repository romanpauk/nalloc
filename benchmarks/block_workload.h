#ifndef NALLOC_BLOCK_WORKLOAD_H
#define NALLOC_BLOCK_WORKLOAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum na_block_pattern {
  NA_BLOCK_LOCAL,
  NA_BLOCK_REMOTE,
  NA_BLOCK_CYCLE,
  NA_BLOCK_LOOKUP,
  NA_BLOCK_ADOPT,
  NA_BLOCK_HANDOFF
};
typedef struct na_block_work na_block_work;
na_block_work *na_block_work_create(enum na_block_pattern pattern,
                                    uint32_t pages, uint32_t stride,
                                    uint32_t count, uint32_t batch);
int na_block_work_run(na_block_work *work);
uint32_t na_block_work_chain(const na_block_work *work);
void na_block_work_destroy(na_block_work *work);
#ifdef __cplusplus
}
#endif
#endif
