#include "heap.h"
#include "owner.h"
#include "vm.h"

#include <errno.h>

typedef struct {
  _Alignas(64) na_owner owner;
  na_block *hot[26];
  struct na_threads *parent;
  na_block **scan;
  uint32_t epoch;
} na_local;

typedef struct na_threads {
  struct na_threads *next;
  _Atomic uint64_t used;
  na_local cells[63];
} na_threads;

_Static_assert(sizeof(na_local) == 256, "bounded active thread metadata");
static _Thread_local struct {
  na_heap *heap;
  na_local *local;
} cache;

static void leave(void *value) {
  na_local *local = value;
  na_threads *parent = local->parent;
  uint64_t bit = UINT64_C(1) << (local - parent->cells);
  if (cache.local == local) {
    cache.local = NULL;
  }
  na_owner_exit(&local->owner);
  atomic_fetch_and_explicit(&parent->used, ~bit, memory_order_release);
}

bool na_heap_init(na_heap *heap, bool huge) {
  atomic_init(&heap->threads, NULL);
  if (!na_pages_init(&heap->pool, huge)) {
    return false;
  }
  int error = pthread_key_create(&heap->key, leave);
  if (error != 0) {
    errno = error;
  }
  return error == 0;
}

static na_local *current(na_heap *heap) {
  return cache.heap == heap && cache.local != NULL
             ? cache.local
             : pthread_getspecific(heap->key);
}

static na_local *enter(na_heap *heap) {
  na_threads *head = atomic_load_explicit(&heap->threads, memory_order_acquire);
  na_threads *group = head;
  uint32_t bit = 64;
  for (; group != NULL; group = group->next) {
    bit = na_reserve(&group->used, 1, 1, UINT64_MAX);
    if (bit != 64) {
      break;
    }
  }
  if (group == NULL) {
    size_t page = heap->pool.page;
    group = na_vm_map(na_round(sizeof(*group), page), page, page, false);
    if (group == NULL) {
      return NULL;
    }
    atomic_init(&group->used, (UINT64_C(1) << 63) | 1U);
    do {
      group->next = head;
    } while (!atomic_compare_exchange_weak_explicit(&heap->threads, &head,
                                                    group, memory_order_release,
                                                    memory_order_relaxed));
    bit = 0;
  }
  na_local *local = &group->cells[bit];
  *local = (na_local){.owner = {.pool = &heap->pool}, .parent = group};
  int error = pthread_setspecific(heap->key, local);
  if (error != 0) {
    leave(local);
    errno = error;
    return NULL;
  }
  return local;
}

static uint32_t small_class(uint32_t size) {
  if (size <= 128) {
    return (size - 1U) / 16U;
  }
  uint32_t shift = 31U - (uint32_t)__builtin_clz(size - 1U) - 2U;
  return 4U * shift + ((size - 1U) >> shift) - 16U;
}

static uint32_t block_class(const na_block *block) {
  return block->span.length == NULL           ? small_class(block->stride)
         : block->stride == block->root->page ? 25U
                                              : 24U;
}

/* Visit one owned span. Close only after invalidating its private hint, and
 * never keep a cursor inside recycled metadata. No other owner can see it. */
static void *inspect(na_local *local, uint32_t key, uint32_t count) {
  na_block *block = *local->scan;
  na_block *next = block->next;
  uint32_t kind = block_class(block);
  (void)na_block_collect(block);
  void *pointer =
      kind == key && key < 26 ? na_block_take(block, count, 1) : NULL;
  if (pointer != NULL) {
    local->hot[key] = block;
  }
  if (block->live == 0) {
    if (kind < 26 && local->hot[kind] == block) {
      local->hot[kind] = NULL;
    }
    *local->scan = next;
    (void)na_block_close(block);
    return NULL;
  }
  local->scan = &block->next;
  return pointer;
}

static void *refill(na_local *local, uint32_t key, uint32_t pages,
                    uint32_t stride, uint32_t count) {
  na_block *block = local->hot[key];
  void *pointer = NULL;
  uint32_t budget = pages;
  if (block == NULL) {
    local->scan = &local->owner.blocks;
    budget = UINT32_MAX;
  }
  while (pointer == NULL && budget-- != 0 && *local->scan != NULL) {
    pointer = inspect(local, key, count);
  }
  if (pointer != NULL) {
    return pointer;
  }
  while (pointer == NULL && (block = na_owner_adopt(&local->owner)) != NULL) {
    if (block_class(block) == key) {
      pointer = na_block_take(block, count, 1);
    }
    if (block->live == 0) {
      local->owner.blocks = block->next;
      (void)na_block_close(block);
    }
  }
  if (pointer == NULL) {
    block = na_owner_open(&local->owner, pages, stride, key >= 24);
    pointer = block == NULL ? NULL : na_block_take(block, count, 1);
  }
  if (pointer != NULL && block != NULL) {
    local->hot[key] = block;
  }
  return pointer;
}

static uint32_t class_stride(uint32_t key, size_t page) {
  return key < 8     ? (key + 1U) * 16U
         : key < 24  ? (5U + key % 4U) << (key / 4U + 3U)
         : key == 24 ? (page == 4096    ? 128U
                        : page <= 16384 ? 256U
                                        : 512U)
                     : (uint32_t)page;
}

void *na_heap_alloc(na_heap *heap, size_t size) {
  size = size == 0 ? 1 : size;
  size_t page = heap->pool.page;
  size_t pages = size <= 2048    ? 1
                 : size <= 65536 ? 65536U / page
                                 : (size - 1U) / page + 1U;
  if (pages > UINT32_MAX - 63U) {
    errno = ENOMEM;
    return NULL;
  }
  uint32_t key = size <= 2048    ? small_class((uint32_t)size)
                 : size <= 65536 ? 24U
                                 : 25U;
  uint32_t stride = class_stride(key, page);
  uint32_t count = key < 24 ? 1 : (uint32_t)((size - 1U) / stride + 1U);
  na_local *local = current(heap);
  if (local == NULL && (local = enter(heap)) == NULL) {
    return NULL;
  }
  cache.heap = heap;
  cache.local = local;
  if (local->scan == NULL || *local->scan == NULL) {
    local->scan = &local->owner.blocks;
  }
  if (++local->epoch % 256U == 0 && *local->scan != NULL) {
    (void)inspect(local, 26, 0);
  }
  na_block *block = local->hot[key];
  void *pointer = block == NULL ? NULL : na_block_take(block, count, 1);
  if (pointer == NULL && block != NULL) {
    (void)na_block_collect(block);
    pointer = na_block_take(block, count, 1);
  }
  return pointer != NULL ? pointer
                         : refill(local, key, (uint32_t)pages, stride, count);
}

void na_heap_free(na_heap *heap, void *pointer) {
  if (pointer != NULL) {
    na_block *block = na_block_find(&heap->pool, pointer);
    na_local *local = current(heap);
    if (local != NULL && local->hot[block_class(block)] == block) {
      na_block_give(block, pointer);
    } else {
      uint32_t first =
          (uint32_t)(((unsigned char *)pointer - block->data) / block->stride);
      na_post(&block->span, first);
    }
  }
}

void na_heap_collect(na_heap *heap) {
  na_local *local = current(heap);
  na_owner temporary = {.pool = &heap->pool};
  na_owner *owner = local == NULL ? &temporary : &local->owner;
  while (na_owner_adopt(owner) != NULL) {
  }
  if (local == NULL) {
    na_owner_exit(owner);
  } else {
    local->scan = &owner->blocks;
    while (*local->scan != NULL) {
      (void)inspect(local, 26, 0);
    }
  }
}

void na_heap_retain(na_heap *heap, size_t bytes) {
  na_heap_collect(heap);
  na_pages_retain(&heap->pool, bytes);
}

bool na_heap_detach(na_heap *heap) {
  na_local *local = current(heap);
  int error = local == NULL ? 0 : pthread_setspecific(heap->key, NULL);
  if (error != 0) {
    errno = error;
    return false;
  }
  if (local != NULL) {
    leave(local);
  }
  return true;
}

bool na_heap_destroy(na_heap *heap) {
  na_threads *head = atomic_load_explicit(&heap->threads, memory_order_relaxed);
  for (na_threads *group = head; group != NULL; group = group->next) {
    if (atomic_load_explicit(&group->used, memory_order_relaxed) !=
        (UINT64_C(1) << 63)) {
      errno = EBUSY;
      return false;
    }
  }
  na_owner owner = {.pool = &heap->pool};
  while (na_owner_adopt(&owner) != NULL) {
  }
  na_owner_exit(&owner);
  if (!na_pages_destroy(&heap->pool)) {
    return false;
  }
  (void)pthread_key_delete(heap->key);
  while (head != NULL) {
    na_threads *next = head->next;
    na_vm_unmap(head, na_round(sizeof(*head), heap->pool.page),
                heap->pool.page);
    head = next;
  }
  return true;
}
