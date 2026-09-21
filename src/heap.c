#include "heap.h"
#include "index.h"
#include "owner.h"
#include "vm.h"

#include <errno.h>
#include <string.h>

typedef struct na_local {
  _Alignas(64) na_owner owner;
  na_block *hot[26];
  na_block *ready[24];
  struct na_threads *parent;
  na_block **scan;
  uint32_t remaining;
} na_local;

typedef struct na_threads {
  struct na_threads *next;
  _Atomic uint64_t used;
  na_local cells[63];
} na_threads;

_Static_assert(sizeof(na_local) == 448, "bounded active thread metadata");
static _Thread_local struct {
  na_heap *heap;
  na_local *local;
  na_local *process;
  /* Immutable routing geometry, valid only while registered in its heap. */
  uintptr_t base;
  size_t bytes;
  _Atomic(na_block *) *routes;
  uint8_t shift;
} cache;

static void leave(void *value) {
  na_local *local = value;
  na_threads *parent = local->parent;
  uint64_t bit = UINT64_C(1) << (local - parent->cells);
  if (cache.local == local) {
    cache.local = NULL;
  }
  if (cache.process == local) {
    cache.process = NULL;
  }
  /* Abandon clears ownership before this thread record or TLS can be reused. */
  cache.bytes = 0;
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

static _Atomic(na_heap *) process_heap;

/* No once-lock or constructor ordering: each contender prepares an unused,
 * guarded heap and publishes it. glibc key creation and these VM calls do not
 * allocate. The winner lives until process exit, including late destructors. */
static __attribute__((noinline, cold)) na_heap *initialize(void) {
  na_heap *heap = NULL;
  size_t page = na_vm_page();
  na_heap *fresh = page == 0 ? NULL : na_vm_map(page, page, page, false);
  if (fresh == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  if (!na_heap_init(fresh, false)) {
    na_vm_unmap(fresh, page, page);
    errno = ENOMEM;
    return NULL;
  }
  if (atomic_compare_exchange_strong_explicit(&process_heap, &heap, fresh,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
    return fresh;
  }
  (void)na_heap_destroy(fresh);
  na_vm_unmap(fresh, page, page);
  return heap;
}

na_heap *na_heap_default(void) {
  return atomic_load_explicit(&process_heap, memory_order_acquire);
}

static na_local *current(const na_heap *heap) {
  if (heap == NULL) {
    return cache.process;
  }
  if (cache.heap == heap && cache.local != NULL) {
    return cache.local;
  }
  int saved = errno;
  na_local *local = pthread_getspecific(heap->key);
  errno = saved;
  return local;
}

/* Keep registration's record initialization out of every allocation's frame. */
static __attribute__((noinline, cold)) na_local *enter(na_heap *heap) {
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
                                                    group, memory_order_acq_rel,
                                                    memory_order_acquire));
    bit = 0;
  }
  na_local *local = &group->cells[bit];
  *local = (na_local){
      .owner = {.pool = &heap->pool}, .parent = group, .remaining = 255};
  /* glibc may calloc while growing TSD. Reentry uses this initialized record.
   */
  cache.heap = heap;
  cache.local = local;
  if (heap == na_heap_default()) {
    cache.process = local;
  }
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

static uint32_t block_class(const na_block *block, size_t page) {
  return block->span.length == NULL ? small_class(block->stride)
         : block->stride == page    ? 25U
                                    : 24U;
}

static na_block *owned(na_local *local, na_block *block) {
  if (block != NULL) {
    block->key = (uint8_t)block_class(block, local->owner.pool->page);
    block->local = local;
    block->ready_next = NULL;
    block->ready_prev = NULL;
    atomic_store_explicit(&block->owner, (uintptr_t)&cache,
                          memory_order_relaxed);
  }
  return block;
}

/* Circular availability queues leave the lifetime cursor stable. Oldest-first
 * selection lets returned slots accumulate instead of cycling single holes.
 * Spans with only one or two slots favor the most recently touched bitmap. */
static void unlink_ready(na_block **head, na_block *block) {
  na_block *next = block->ready_next, *prev = block->ready_prev;
  if (*head == block) {
    *head = next == block ? NULL : next;
  }
  prev->ready_next = next;
  next->ready_prev = prev;
  block->ready_prev = NULL;
}

static void unready(na_block *block) {
  if (block->ready_prev != NULL) {
    unlink_ready(&block->local->ready[block->key], block);
  }
}

static __attribute__((noinline)) void ready(na_block *block) {
  na_local *local = block->local;
  uint32_t key = block->key;
  if (key < 24 && block->span.hint != 0 && block != local->hot[key] &&
      block->ready_prev == NULL) {
    na_block **head = &local->ready[key];
    na_block *current = local->hot[key];
    /* Select exactly the span the next fixed refill would choose. */
    if (block->span.capacity <= 2 && current != NULL &&
        current->span.hint == 0) {
      local->hot[key] = block;
      return;
    }
    if (*head == NULL) {
      *head = block;
      block->ready_next = block;
      block->ready_prev = block;
    } else {
      block->ready_next = *head;
      block->ready_prev = (*head)->ready_prev;
      block->ready_prev->ready_next = block;
      (*head)->ready_prev = block;
      if (block->span.capacity <= 2) {
        *head = block;
      }
    }
  }
}

/* Visit one owned span. Close only after invalidating its private hint, and
 * never keep a cursor inside recycled metadata. No other owner can see it. */
static __attribute__((noinline)) void *
inspect(na_local *local, uint32_t key, uint32_t count, uint32_t alignment) {
  na_block *block = *local->scan;
  na_block *next = block->next;
  uint32_t kind = block->key;
  uint32_t returned = na_block_collect(block);
  void *pointer =
      kind == key && key < 26 ? na_block_take(block, count, alignment) : NULL;
  if (pointer != NULL) {
    unready(block);
    local->hot[key] = block;
  }
  if (pointer == NULL && na_block_empty(block)) {
    if (kind < 26 && local->hot[kind] == block) {
      local->hot[kind] = NULL;
    }
    *local->scan = next;
    unready(block);
    na_block_retire(block);
    return NULL;
  }
  if (pointer == NULL && returned != 0) {
    ready(block);
  }
  local->scan = &block->next;
  return pointer;
}

static __attribute__((noinline)) void *refill(na_local *local, uint32_t key,
                                              uint32_t pages, uint32_t stride,
                                              uint32_t count,
                                              uint32_t alignment) {
  na_block *block = local->hot[key];
  void *pointer = NULL;
  uint32_t budget = pages;
  if (block == NULL) {
    local->scan = &local->owner.blocks;
    budget = UINT32_MAX;
  }
  while (pointer == NULL && budget-- != 0 && *local->scan != NULL) {
    pointer = inspect(local, key, count, alignment);
  }
  if (pointer != NULL) {
    return pointer;
  }
  while (pointer == NULL &&
         (block = owned(local, na_owner_adopt(&local->owner))) != NULL) {
    if (block->key == key) {
      pointer = na_block_take(block, count, alignment);
    }
    if (pointer == NULL && na_block_empty(block)) {
      local->owner.blocks = block->next;
      na_block_retire(block);
    } else if (pointer == NULL) {
      ready(block);
    }
  }
  if (pointer == NULL) {
    size_t align = (size_t)alignment * stride / local->owner.pool->page;
    block = owned(local, na_owner_open(&local->owner, pages, stride, key >= 24,
                                       align == 0 ? 1 : (uint32_t)align));
    pointer = block == NULL ? NULL : na_block_take(block, count, alignment);
  }
  if (pointer != NULL && block != NULL) {
    unready(block);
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

/* Continue with known geometry and context; collection and selection stay
 * shared. */
static __attribute__((noinline)) void *supply(na_local *local, uint32_t key,
                                              uint32_t pages, uint32_t stride,
                                              uint32_t count, uint32_t units,
                                              bool exhausted) {
  if (local->scan == NULL || *local->scan == NULL) {
    local->scan = &local->owner.blocks;
  }
  if (local->remaining-- == 0) {
    local->remaining = 255;
    if (*local->scan != NULL) {
      (void)inspect(local, 26, 0, 1);
    }
  }
  na_block *block = local->hot[key];
  void *pointer =
      block == NULL || exhausted ? NULL : na_block_take(block, count, units);
  if (pointer == NULL && block != NULL && na_block_collect(block) != 0) {
    pointer = na_block_take(block, count, units);
  }
  if (pointer == NULL) {
    pointer = refill(local, key, (uint32_t)pages, stride, count, units);
  }
  if (pointer == NULL) {
    errno = ENOMEM;
  }
  return pointer;
}

static __attribute__((noinline)) void *
fixed_refill(na_local *local, uint32_t key, na_block *exhausted) {
  na_block **head = &local->ready[key];
  na_block *block = *head;
  if (block != NULL) {
    unlink_ready(head, block);
    local->hot[key] = block;
    --local->remaining;
    return na_block_take_fixed(block);
  }
  return supply(local, key, 1, exhausted->stride, 1, 1, true);
}

static void *allocate(na_heap *heap, size_t size, uint32_t key,
                      size_t alignment) {
  if (heap == NULL) {
    heap = na_heap_default();
  }
  if (heap == NULL && (heap = initialize()) == NULL) {
    return NULL;
  }
  size_t page = heap->pool.page;
  size_t pages = key < 24    ? 1
                 : key == 24 ? 65536U / page
                             : (size - 1U) / page + 1U;
  if (pages > UINT32_MAX - 63U) {
    errno = ENOMEM;
    return NULL;
  }
  uint32_t stride = class_stride(key, page);
  uint32_t count = key < 24 ? 1 : (uint32_t)((size - 1U) / stride + 1U);
  uint32_t units =
      key < 24 || alignment <= stride ? 1 : (uint32_t)(alignment / stride);
  na_local *local = current(heap);
  if (local == NULL && (local = enter(heap)) == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  cache.heap = heap;
  cache.local = local;
  return supply(local, key, (uint32_t)pages, stride, count, units, false);
}

/* Empty TLS or a maintenance boundary goes through the shared slow path. */
static na_local *active(na_heap *heap) {
  na_local *local = heap == NULL         ? cache.process
                    : cache.heap == heap ? cache.local
                                         : NULL;
  return local != NULL && local->remaining != 0 ? local : NULL;
}

/* Variable search may need a frame; keep it out of the fixed hit. */
static __attribute__((noinline)) void *variable(na_heap *heap, size_t size,
                                                uint32_t key) {
  na_local *local = active(heap);
  na_block *block = local == NULL ? NULL : local->hot[key];
  if (block != NULL) {
    size_t count = ((size - 1U) >> block->shift) + 1U;
    void *pointer = count > block->span.capacity
                        ? NULL
                        : na_block_take(block, (uint32_t)count, 1);
    if (pointer != NULL) {
      --local->remaining;
      return pointer;
    }
  }
  return allocate(heap, size, key, 1);
}

static __attribute__((always_inline)) inline void *
fixed(na_heap *heap, size_t size, uint32_t key) {
  na_local *local = active(heap);
  if (local != NULL) {
    na_block *block = local->hot[key];
    /* One native page and strides >= 16 fit the 4096-slot summary. */
    if (block != NULL) {
      void *pointer = na_block_take_fixed(block);
      if (pointer != NULL) {
        --local->remaining;
        return pointer;
      }
      return fixed_refill(local, key, block);
    }
  }
  return allocate(heap, size, key, 1);
}

/* Keep logarithmic classification out of tiny hits; both inline the same
 * fixed operation and tail-call shared refill and initialization. */
static __attribute__((noinline)) void *larger(na_heap *heap, size_t size) {
  if (size <= 2048) {
    return fixed(heap, size, small_class((uint32_t)size));
  }
  return size <= 65536 ? variable(heap, size, 24) : allocate(heap, size, 25, 1);
}

void *na_heap_alloc(na_heap *heap, size_t size) {
  if (size > 128) {
    return larger(heap, size);
  }
  size = size == 0 ? 1 : size;
  return fixed(heap, size, ((uint32_t)size - 1U) / 16U);
}

void *na_heap_aligned_alloc(na_heap *heap, size_t alignment, size_t size) {
  if (alignment == 0 || (alignment & (alignment - 1U)) != 0) {
    errno = EINVAL;
    return NULL;
  }
  if (alignment <= 16) {
    return na_heap_alloc(heap, size);
  }
  size = size == 0 ? 1 : size;
  /* Preserve the process selector until the allocation slow path needs it. */
  if (size <= 2048 && alignment <= 2048) {
    return na_heap_alloc(heap, na_round(size, alignment));
  }
  if (heap == NULL) {
    heap = na_heap_default();
  }
  if (heap == NULL && (heap = initialize()) == NULL) {
    return NULL;
  }
  if (alignment / heap->pool.page > UINT32_MAX) {
    errno = ENOMEM;
    return NULL;
  }
  return allocate(heap, size,
                  size > 65536 || alignment > heap->pool.page ? 25U : 24U,
                  alignment);
}

void *na_heap_calloc(na_heap *heap, size_t count, size_t size) {
  size_t bytes;
  if (__builtin_mul_overflow(count, size, &bytes)) {
    errno = ENOMEM;
    return NULL;
  }
  void *pointer = na_heap_alloc(heap, bytes);
  if (pointer != NULL) {
    memset(pointer, 0, bytes);
  }
  return pointer;
}

static na_block *cached_block(uintptr_t offset) {
  /* Bounds are cached; the route must reflect every retyping of its page. */
  return atomic_load_explicit(&cache.routes[offset >> cache.shift],
                              memory_order_relaxed);
}

static na_block *lookup(const na_heap *heap, na_local *local,
                        const void *pointer) {
  uintptr_t offset = (uintptr_t)pointer - cache.base;
  if (offset < cache.bytes) {
    return cached_block(offset);
  }
  if (heap == NULL) {
    heap = na_heap_default();
  }
  na_root *root = na_root_find(&heap->pool, pointer);
  if (local != NULL && root != NULL) {
    cache.base = (uintptr_t)root->data;
    cache.bytes = (size_t)root->capacity * root->page;
    cache.routes = root->route;
    cache.shift = root->page_shift;
  }
  return na_block_at(root, pointer);
}

size_t na_heap_usable_size(const na_heap *heap, const void *pointer) {
  if (pointer == NULL) {
    return 0;
  }
  na_block *block = lookup(heap, current(heap), pointer);
  return (size_t)block->stride *
         (block->span.length == NULL
              ? 1U
              : block->span.length[na_block_index(
                    (size_t)((const unsigned char *)pointer - block->data),
                    block)]);
}

void *na_heap_realloc(na_heap *heap, void *pointer, size_t size) {
  if (pointer == NULL) {
    return na_heap_alloc(heap, size);
  }
  if (size == 0) {
    na_heap_free(heap, pointer);
    return NULL;
  }
  size_t capacity = na_heap_usable_size(heap, pointer);
  if (size <= capacity) {
    return pointer;
  }
  void *replacement = na_heap_alloc(heap, size);
  if (replacement != NULL) {
    memcpy(replacement, pointer, capacity);
    na_heap_free(heap, pointer);
  }
  return replacement;
}

static __attribute__((noinline)) void
release_block(na_block *block, void *pointer, uintptr_t owner) {
  uint32_t first =
      na_block_index((size_t)((unsigned char *)pointer - block->data), block);
  if (atomic_load_explicit(&block->owner, memory_order_relaxed) == owner) {
    if (block->key < 24) {
      bool full = block->span.hint == 0;
      na_give_fixed(&block->span, (uint64_t *)(block + 1), first);
      if (full) {
        ready(block);
      }
    } else {
      na_give(&block->span, (uint64_t *)(block + 1), first);
    }
  } else {
    na_post(&block->span, first);
  }
}

static __attribute__((noinline)) void release_slow(na_heap *heap,
                                                   void *pointer) {
  release_block(lookup(heap, current(heap), pointer), pointer,
                (uintptr_t)&cache);
}

__attribute__((noinline)) void na_heap_free(na_heap *heap, void *pointer) {
  if (pointer != NULL) {
    uintptr_t offset = (uintptr_t)pointer - cache.base;
    if (offset >= cache.bytes) {
      release_slow(heap, pointer);
    } else {
      release_block(cached_block(offset), pointer, (uintptr_t)&cache);
    }
  }
}

void na_heap_collect(na_heap *heap) {
  na_local *local = current(heap);
  na_owner temporary = {.pool = &heap->pool};
  na_owner *owner = local == NULL ? &temporary : &local->owner;
  na_block *block;
  while ((block = na_owner_adopt(owner)) != NULL) {
    if (local != NULL) {
      (void)owned(local, block);
      ready(block);
    }
  }
  if (local == NULL) {
    na_owner_exit(owner);
  } else {
    local->scan = &owner->blocks;
    while (*local->scan != NULL) {
      (void)inspect(local, 26, 0, 1);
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
