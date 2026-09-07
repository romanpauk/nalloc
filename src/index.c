#include "index.h"
#include "vm.h"

static size_t bucket(uintptr_t address) {
  return (address >> NA_ROOT_SHIFT) & (NA_BUCKETS - 1U);
}

bool na_index_add(na_pool *pool, na_root *root) {
  na_index *index = atomic_load_explicit(&pool->index, memory_order_acquire);
  if (index == NULL) {
    size_t bytes = na_round(sizeof(*index), pool->page);
    na_index *fresh = na_vm_map(bytes, pool->page, pool->page, false);
    if (fresh == NULL) {
      return false;
    }
    for (unsigned i = 0; i < NA_BUCKETS; ++i) {
      atomic_init(&fresh->buckets[i], NULL);
    }
    if (atomic_compare_exchange_strong_explicit(&pool->index, &index, fresh,
                                                memory_order_acq_rel,
                                                memory_order_acquire)) {
      index = fresh;
    } else {
      na_vm_unmap(fresh, bytes, pool->page);
    }
  }
  na_link *links = na_links(root);
  for (size_t i = 0; i < na_links_count(root); ++i) {
    size_t key = bucket((uintptr_t)root->data + (i << NA_ROOT_SHIFT));
    na_link *head =
        atomic_load_explicit(&index->buckets[key], memory_order_relaxed);
    links[i].root = root;
    do {
      links[i].next = head;
    } while (!atomic_compare_exchange_weak_explicit(
        &index->buckets[key], &head, &links[i], memory_order_release,
        memory_order_relaxed));
  }
  return true;
}

na_root *na_root_find(const na_pool *pool, const void *pointer) {
  na_index *index = atomic_load_explicit(&pool->index, memory_order_acquire);
  if (index == NULL) {
    return NULL;
  }
  uintptr_t address = (uintptr_t)pointer;
  na_link *link = atomic_load_explicit(&index->buckets[bucket(address)],
                                       memory_order_acquire);
  for (; link != NULL; link = link->next) {
    na_root *root = link->root;
    if (address >= (uintptr_t)root->data &&
        address - (uintptr_t)root->data < (size_t)root->capacity * root->page) {
      return root;
    }
  }
  return NULL;
}

void na_index_destroy(na_pool *pool) {
  na_index *index = atomic_load_explicit(&pool->index, memory_order_relaxed);
  if (index != NULL) {
    na_vm_unmap(index, na_round(sizeof(*index), pool->page), pool->page);
    atomic_store_explicit(&pool->index, NULL, memory_order_relaxed);
  }
}
