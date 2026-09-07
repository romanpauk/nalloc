#include "block.h"
#include "index.h"
#include "vm.h"

#include <errno.h>

_Static_assert(sizeof(na_block) == 64, "one cache line per span descriptor");

static na_block *slot(na_root *root, uint32_t first) {
  return (na_block *)(root->slots + (size_t)first * na_slot_size(root->page));
}

na_block *na_block_open(na_pool *pool, uint32_t pages, uint32_t stride,
                        bool variable) {
  size_t capacity = stride == 0 ? 0 : (size_t)pages * pool->page / stride;
  size_t words = (capacity + 63U) / 64U;
  size_t map_bytes = na_round(words * sizeof(uint64_t), 64);
  size_t needed = sizeof(na_block) + 2U * map_bytes +
                  (variable ? capacity * sizeof(uint32_t) : 0);
  if (stride < 16 || capacity == 0 || capacity > UINT32_MAX ||
      needed > (size_t)pages * na_slot_size(pool->page)) {
    errno = EINVAL;
    return NULL;
  }
  na_pages run = na_pages_take(pool, pages, 1);
  if (run.root == NULL) {
    return NULL;
  }
  na_block *block = slot(run.root, run.first);
  uint64_t *used = (uint64_t *)(block + 1);
  _Atomic uint64_t *returned =
      (_Atomic uint64_t *)((unsigned char *)used + map_bytes);
  uint32_t *length =
      variable ? (uint32_t *)((unsigned char *)returned + map_bytes) : NULL;
  for (size_t word = 0; word < words; ++word) {
    used[word] = 0;
    atomic_init(&returned[word], 0);
  }
  *block = (na_block){{used, returned, length, (uint32_t)capacity, 0},
                      run,
                      na_pages_data(run),
                      stride,
                      0};
  /* A valid pointer keeps its allocation occupied until the final return RMW.
   * Therefore routing and geometry cannot be recycled while it is looked up. */
  for (uint32_t i = 0; i < run.count; ++i) {
    atomic_store_explicit(&run.root->route[run.first + i], run.first + 1U,
                          memory_order_release);
  }
  return block;
}

void *na_block_take(na_block *block, uint32_t count, uint32_t alignment) {
  uint32_t first = na_take(&block->span, count, alignment);
  if (first == block->span.capacity) {
    return NULL;
  }
  ++block->live;
  return block->data + (size_t)first * block->stride;
}

void na_block_give(na_block *block, void *pointer) {
  uint32_t first =
      (uint32_t)(((unsigned char *)pointer - block->data) / block->stride);
  na_give(&block->span, first);
  --block->live;
}

na_block *na_block_find(const na_pool *pool, const void *pointer) {
  na_root *root = na_root_find(pool, pointer);
  if (root == NULL) {
    return NULL;
  }
  size_t page = ((uintptr_t)pointer - (uintptr_t)root->data) / root->page;
  uint32_t first =
      atomic_load_explicit(&root->route[page], memory_order_acquire);
  return first == 0 ? NULL : slot(root, first - 1U);
}

void na_block_post(const na_pool *pool, void *pointer) {
  na_block *block = na_block_find(pool, pointer);
  uint32_t first =
      (uint32_t)(((unsigned char *)pointer - block->data) / block->stride);
  na_post(&block->span,
          first); /* Last descriptor access; owner may recycle it. */
}

uint32_t na_block_collect(na_block *block) {
  uint32_t count = na_collect(&block->span);
  block->live -= count;
  return count;
}

bool na_block_close(na_block *block) {
  (void)na_block_collect(block);
  if (block->live != 0) {
    errno = EBUSY;
    return false;
  }
  na_pages run = block->pages;
  for (uint32_t i = 0; i < run.count; ++i) {
    atomic_store_explicit(&run.root->route[run.first + i], 0,
                          memory_order_relaxed);
  }
  na_pages_give(run);
  return true;
}
