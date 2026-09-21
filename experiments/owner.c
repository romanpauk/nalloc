#define _GNU_SOURCE
#include "owner.h"
#include "report.h"

#include <string.h>

int main(int argc, char **argv) {
  require(argc == 1 || (argc == 2 && strcmp(argv[1], "--huge") == 0));
  na_pool pool;
  require(na_pages_init(&pool, argc == 2));
  na_owner owner = {.pool = &pool};
  void *volatile objects[512] = {0};
  printf("page_bytes=%zu slot_bytes=%zu owner_bytes=%zu huge_advice=%u\n",
         pool.page, na_slot_size(pool.page), sizeof(owner),
         (unsigned)pool.huge);
  puts("stage,minor_faults,payload_resident_pages,metadata_resident_pages,"
       "payload_rss_kib,anon_huge_kib,retained_free_pages");
  long before = faults();
  na_block *block = na_owner_open(&owner, 1, 16, false, 1);
  require(block != NULL);
  na_root *root = na_root_find(&pool, block->data);
  uint32_t pages = root->capacity;
  require(pages >= 64 && pages <= 512);
  objects[0] = na_block_take(block, 1, 1);
  require(objects[0] != NULL);
  report("first_object_untouched", before, &pool, root, 0);

  before = faults();
  for (uint32_t i = 1; i < pages; ++i) {
    block = na_owner_open(&owner, 1, 16, false, 1);
    require(block != NULL && na_root_find(&pool, block->data) == root);
    objects[i] = na_block_take(block, 1, 1);
    require(objects[i] != NULL);
  }
  report("all_fixed_metadata", before, &pool, root, 0);
  require(resident(root->data, pages * pool.page, pool.page) == 0);

  before = faults();
  for (uint32_t i = 0; i < pages; ++i) {
    *(unsigned char *)objects[i] = 73;
  }
  report("fixed_payload_touch", before, &pool, root, 0);
  void *survivor = objects[17];
  require(survivor != NULL);

  before = faults();
  na_owner_exit(&owner);
  require(owner.blocks == NULL);
  report("owner_exit", before, &pool, root, 0);

  before = faults();
  for (uint32_t i = 0; i < pages; ++i) {
    if (i != 17) {
      na_block_post(&pool, objects[i]);
    }
  }
  require(na_pages_trim(&pool) ==
          0); /* Returned objects still await adoption. */
  report("returns_and_trim_before_adoption", before, &pool, root, 0);

  before = faults();
  uint32_t adopted = 0;
  while (na_owner_adopt(&owner) != NULL) {
    ++adopted;
    na_owner_collect(&owner);
  }
  require(adopted == pages && owner.blocks != NULL);
  report("adopt_and_collect", before, &pool, root, 0);

  before = faults();
  require(na_pages_trim(&pool) == pages - 1U);
  report("trim_with_survivor", before, &pool, root, 0);
  require(*(unsigned char *)survivor == 73);

  before = faults();
  na_block_post(&pool, survivor);
  na_owner_collect(&owner);
  block = na_owner_open(&owner, pages, (uint32_t)pool.page, true, 1);
  require(block != NULL && na_root_find(&pool, block->data) == root);
  unsigned char *large = na_block_take(block, pages, 1);
  require(large != NULL);
  for (uint32_t i = 0; i < pages; ++i) {
    large[(size_t)i * pool.page] = 42;
  }
  report("large_retype_after_trim", before, &pool, root, 0);
  na_block_post(&pool, large);
  na_owner_exit(&owner);
  require(na_pages_destroy(&pool));
  return 0;
}
