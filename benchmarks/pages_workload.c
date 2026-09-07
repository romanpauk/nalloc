#include "pages_workload.h"
#include "pages.h"

#include <stdlib.h>

struct na_page_work {
  na_pool pool;
  uint32_t count, batch;
  int touch;
  na_pages runs[];
};

int na_page_work_run(na_page_work *work, unsigned thread) {
  na_pages *runs = work->runs + (size_t)thread * work->batch;
  uint32_t made = 0;
  for (; made < work->batch; ++made) {
    runs[made] = na_pages_take(&work->pool, work->count, 1);
    if (runs[made].root == NULL) {
      break;
    }
    if (work->touch) {
      unsigned char *data = na_pages_data(runs[made]);
      for (uint32_t page = 0; page < work->count; ++page) {
        data[(size_t)page * work->pool.page] = 1;
      }
    }
  }
  for (uint32_t i = 0; i < made; ++i) {
    na_pages_give(runs[i]);
  }
  return made == work->batch;
}

na_page_work *na_page_work_create(uint32_t count, uint32_t batch,
                                  unsigned threads, int touch) {
  na_page_work *work =
      malloc(sizeof(*work) + (size_t)batch * threads * sizeof(na_pages));
  if (work == NULL) {
    return NULL;
  }
  if (!na_pages_init(&work->pool, false)) {
    free(work);
    return NULL;
  }
  work->count = count;
  work->batch = batch;
  work->touch = touch;
  /* Warm enough backing for every thread, and touch only when requested. */
  work->batch *= threads;
  int ok = na_page_work_run(work, 0);
  work->batch = batch;
  if (!ok) {
    na_page_work_destroy(work);
    return NULL;
  }
  return work;
}

void na_page_work_destroy(na_page_work *work) {
  if (!na_pages_destroy(&work->pool)) {
    abort();
  }
  free(work);
}

uint32_t na_page_work_roots(const na_page_work *work) {
  uint32_t count = 0;
  for (na_root *root = atomic_load(&work->pool.roots); root != NULL;
       root = root->next) {
    ++count;
  }
  return count;
}
