#define _GNU_SOURCE
#include "pages.h"
#include "report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>

static void touch(na_pages run, unsigned char value) {
  unsigned char *data = na_pages_data(run);
  for (uint32_t i = 0; i < run.count; ++i) {
    data[(size_t)i * run.root->page] = value;
  }
}

int main(int argc, char **argv) {
  require(argc == 1 || (argc == 2 && strcmp(argv[1], "--huge") == 0));
  na_pool pool;
  require(na_pages_init(&pool, argc == 2));
  uint32_t count = (uint32_t)(2U * 1024U * 1024U / pool.page);
  if (count < 64) {
    count = 64;
  }
  na_pages runs[512] = {0};
  printf("page_bytes=%zu pages=%u huge_advice=%u\n", pool.page, count,
         (unsigned)pool.huge);
  puts("stage,minor_faults,payload_resident_pages,metadata_resident_pages,"
       "payload_rss_kib,anon_huge_kib,retained_free_pages");
  long before = faults();
  na_pages large = na_pages_take(&pool, count, 1);
  require(large.root != NULL && large.root->capacity == count);
  report("untouched", before, &pool, large.root, 0);
  require(resident(large.root->data, count * pool.page, pool.page) == 0);

  before = faults();
  touch(large, 1);
  na_pages_give(large);
  report("large_touch", before, &pool, large.root, 0);

  before = faults();
  for (uint32_t i = 0; i < count; ++i) {
    runs[i] = na_pages_take(&pool, 1, 1);
    require(runs[i].root == large.root && runs[i].first == i);
    touch(runs[i], 73);
  }
  for (uint32_t i = 0; i < count; ++i) {
    if (i != 17) {
      na_pages_give(runs[i]);
    }
  }
  report("single_page_reuse", before, &pool, large.root, 0);
  na_pages survivor = runs[17];

  before = faults();
  for (uint32_t i = 0; i < count / 32U; ++i) {
    runs[i] = na_pages_take(&pool, 16, 1);
    require(runs[i].root == large.root);
    touch(runs[i], 2);
  }
  for (uint32_t i = 0; i < count / 32U; ++i) {
    na_pages_give(runs[i]);
  }
  report("variable_reuse_with_survivor", before, &pool, large.root, 0);

  before = faults();
  require(na_pages_trim(&pool) == count - 1U);
  report("trim_with_survivor", before, &pool, large.root, 0);
  require(*(unsigned char *)na_pages_data(survivor) == 73);
  /* THP may retain a larger resident unit around the surviving native page. */
  if (!pool.huge) {
    require(resident(large.root->data, count * pool.page, pool.page) == 1);
  }

  before = faults();
  for (uint32_t i = 0; i < count - 1U; ++i) {
    runs[i] = na_pages_take(&pool, 1, 1);
    require(runs[i].root == large.root);
    touch(runs[i], 3);
  }
  for (uint32_t i = 0; i < count - 1U; ++i) {
    na_pages_give(runs[i]);
  }
  report("refault_after_trim", before, &pool, large.root, 0);
  require(*(unsigned char *)na_pages_data(survivor) == 73);
  na_pages_give(survivor);
  require(na_pages_destroy(&pool));
  return 0;
}
