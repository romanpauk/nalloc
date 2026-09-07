#ifndef NALLOC_PAGES_WORKLOAD_H
#define NALLOC_PAGES_WORKLOAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct na_page_work na_page_work;
na_page_work *na_page_work_create(uint32_t count, uint32_t batch,
                                  unsigned threads, int touch);
int na_page_work_run(na_page_work *work, unsigned thread);
uint32_t na_page_work_roots(const na_page_work *work);
void na_page_work_destroy(na_page_work *work);

#ifdef __cplusplus
}
#endif
#endif
