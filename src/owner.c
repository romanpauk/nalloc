#include "owner.h"

static na_block *attach(na_owner *owner, na_block *block) {
  if (block != NULL) {
    block->next = owner->blocks;
    owner->blocks = block;
  }
  return block;
}

static void sweep(na_owner *owner, bool exiting) {
  na_block **link = &owner->blocks;
  while (*link != NULL) {
    na_block *block = *link;
    na_block *next = block->next; /* Snapshot before close or publication. */
    if (na_block_close(block)) {
      *link = next;
    } else if (exiting) {
      *link = next;
      na_block_abandon(block);
    } else {
      link = &block->next;
    }
  }
}

na_block *na_owner_open(na_owner *owner, uint32_t pages, uint32_t stride,
                        bool variable, uint32_t alignment) {
  return attach(owner,
                na_block_open(owner->pool, pages, stride, variable, alignment));
}

na_block *na_owner_adopt(na_owner *owner) {
  na_block *block = na_block_adopt(owner->pool);
  if (block != NULL) {
    (void)na_block_collect(block);
  }
  return attach(owner, block);
}

void na_owner_collect(na_owner *owner) { sweep(owner, false); }
void na_owner_exit(na_owner *owner) { sweep(owner, true); }
