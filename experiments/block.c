#define _GNU_SOURCE
#include "block.h"
#include "report.h"

#include <string.h>

int main(int argc, char **argv) {
  require(argc == 1 || (argc == 2 && strcmp(argv[1], "--huge") == 0));
  na_pool pool;
  require(na_pages_init(&pool, argc == 2));
  /* Volatile fixture initialization faults its own pages before measurement. */
  na_block *volatile blocks[512] = {0};
  void *volatile objects[512] = {0};
  printf("page_bytes=%zu slot_bytes=%zu huge_advice=%u\n", pool.page,
         na_slot_size(pool.page), (unsigned)pool.huge);
  puts("stage,minor_faults,payload_resident_pages,metadata_resident_pages,"
       "payload_rss_kib,anon_huge_kib,retained_free_pages");
  long before = faults();
  blocks[0] = na_block_open(&pool, 1, 16, false, 1);
  require(blocks[0] != NULL);
  na_root *root = na_root_find(&pool, blocks[0]->data);
  uint32_t pages = root->capacity;
  require(pages <= 512);
  report("first_span_untouched", before, &pool, root, 0);

  before = faults();
  for (uint32_t i = 1; i < pages; ++i) {
    blocks[i] = na_block_open(&pool, 1, 16, false, 1);
    require(blocks[i] != NULL && na_root_find(&pool, blocks[i]->data) == root);
  }
  report("all_fixed_metadata", before, &pool, root, 0);
  require(resident(root->data, pages * pool.page, pool.page) == 0);

  before = faults();
  for (uint32_t i = 0; i < pages; ++i) {
    objects[i] = na_block_take(blocks[i], 1, 1);
    require(objects[i] != NULL &&
            na_block_find(&pool, objects[i]) == blocks[i]);
    *(unsigned char *)objects[i] = 73;
  }
  report("fixed_payload_touch", before, &pool, root, 0);
  na_block *survivor = blocks[17];
  void *survivor_pointer = objects[17];

  before = faults();
  for (uint32_t i = 0; i < pages; ++i) {
    if (i != 17) {
      na_block_post(&pool, objects[i]);
      require(na_block_close(blocks[i]));
    }
  }
  uint32_t medium = pages / 16U - 1U;
  for (uint32_t i = 0; i < medium; ++i) {
    blocks[i] = na_block_open(&pool, 16, 128, true, 1);
    require(blocks[i] != NULL && na_root_find(&pool, blocks[i]->data) == root);
    objects[i] = na_block_take(blocks[i], 17, 1);
    require(objects[i] != NULL &&
            na_block_find(&pool, objects[i]) == blocks[i]);
    memset(objects[i], 91, 17U * 128U);
  }
  for (uint32_t i = 0; i < medium; ++i) {
    na_block_post(&pool, objects[i]);
    require(na_block_close(blocks[i]));
  }
  require(*(unsigned char *)survivor_pointer == 73);
  report("variable_reuse_with_survivor", before, &pool, root, 0);

  before = faults();
  require(na_pages_trim(&pool) == pages - 1U);
  report("trim_with_survivor", before, &pool, root, 0);
  require(*(unsigned char *)survivor_pointer == 73);
  if (!pool.huge) {
    require(resident(root->data, pages * pool.page, pool.page) == 1);
  }

  before = faults();
  for (uint32_t i = 0; i < pages - 1U; ++i) {
    blocks[i] = na_block_open(&pool, 1, 32, false, 1);
    require(blocks[i] != NULL && na_root_find(&pool, blocks[i]->data) == root);
    objects[i] = na_block_take(blocks[i], 1, 1);
    require(objects[i] != NULL);
    *(unsigned char *)objects[i] = 42;
  }
  for (uint32_t i = 0; i < pages - 1U; ++i) {
    na_block_post(&pool, objects[i]);
    require(na_block_close(blocks[i]));
  }
  report("fixed_refault_after_trim", before, &pool, root, 0);
  require(*(unsigned char *)survivor_pointer == 73);
  na_block_post(&pool, survivor_pointer);
  require(na_block_close(survivor));
  require(na_pages_destroy(&pool));
  return 0;
}
