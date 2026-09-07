#include "block.h"
#include "index.h"
#include "vm.h"

#include <errno.h>

_Static_assert(sizeof(na_block) == 64, "one cache line per span descriptor");

static na_block *slot(na_root *root, uint32_t first) {
  return (na_block *)(root->slots + (size_t)first * na_slot_size(root->page));
}

na_block *na_block_open(na_pool *pool, uint32_t pages, uint32_t stride,
                        bool variable, uint32_t alignment) {
  size_t capacity = stride == 0 ? 0 : (size_t)pages * pool->page / stride;
  size_t words = (capacity + 63U) / 64U;
  size_t map_bytes = na_round(words * sizeof(uint64_t), 64);
  size_t length_bytes = variable ? capacity * sizeof(uint32_t) : 0;
  /* Short lengths fit in local padding. Keep bitmaps adjacent so large spans
   * do not fault at both ends of an otherwise untouched length reservation. */
  bool packed = words * sizeof(uint64_t) + length_bytes <= map_bytes;
  size_t needed =
      sizeof(na_block) + 2U * map_bytes + (packed ? 0 : length_bytes);
  if (stride < 16 || stride > pool->page ||
      (variable && (stride & (stride - 1U)) != 0) || capacity == 0 ||
      capacity > UINT32_MAX ||
      needed > (size_t)pages * na_slot_size(pool->page)) {
    errno = EINVAL;
    return NULL;
  }
  na_pages run = na_pages_take(pool, pages, alignment);
  if (run.root == NULL) {
    return NULL;
  }
  na_block *block = slot(run.root, run.first);
  uint64_t *used = (uint64_t *)(block + 1);
  _Atomic uint64_t *returned =
      (_Atomic uint64_t *)((unsigned char *)used + map_bytes);
  uint32_t *length =
      variable
          ? (uint32_t *)((unsigned char *)used +
                         (packed ? words * sizeof(uint64_t) : 2U * map_bytes))
          : NULL;
  for (size_t word = 0; word < words; ++word) {
    used[word] = 0;
    atomic_init(&returned[word], 0);
  }
  *block = (na_block){{used, returned, length, (uint32_t)capacity, 0},
                      run.root,
                      na_pages_data(run),
                      NULL,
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
  uint32_t first =
      na_take(&block->span, count, alignment,
              alignment == 1 || block->span.length == NULL
                  ? 0
                  : (uint32_t)((uintptr_t)block->data / block->stride));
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
  na_root *root = block->root;
  /* stride <= page leaves less than one page of unused tail. */
  na_pages run = {
      root, (uint32_t)((size_t)(block->data - root->data) / root->page),
      (uint32_t)(na_round((size_t)block->span.capacity * block->stride,
                          root->page) /
                 root->page)};
  for (uint32_t i = 0; i < run.count; ++i) {
    atomic_store_explicit(&run.root->route[run.first + i], 0,
                          memory_order_relaxed);
  }
  na_pages_give(run);
  return true;
}

void na_block_abandon(na_block *block) {
  na_root *root = block->root;
  size_t first = (size_t)(block->data - root->data) / root->page;
  atomic_fetch_or_explicit(&na_abandoned(root)[first / 64U],
                           UINT64_C(1) << (first % 64U), memory_order_release);
  /* No descriptor access after publication: an adopter may already close it. */
}

na_block *na_block_adopt(na_pool *pool) {
  na_root *root = atomic_load_explicit(&pool->roots, memory_order_acquire);
  for (; root != NULL; root = root->next) {
    for (uint32_t word = 0; word < root->capacity / 64U; ++word) {
      _Atomic uint64_t *map = &na_abandoned(root)[word];
      uint64_t ready = atomic_load_explicit(map, memory_order_relaxed);
      while (ready != 0) {
        uint32_t bit = (uint32_t)__builtin_ctzll(ready);
        if (atomic_compare_exchange_weak_explicit(
                map, &ready, ready & (ready - 1U), memory_order_acquire,
                memory_order_relaxed)) {
          /* ABA is harmless: only stable control was read before the claim.
           * The claimed bit protects the current span, not an earlier one. */
          return slot(root, word * 64U + bit);
        }
      }
    }
  }
  return NULL;
}
