#include "heap.h"
#include "index.h"
#include "owner.h"
#include "vm.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* Keys 0..CLASSES-1 are fixed strides: multiples of 16 through 128, then four
 * per power of two up to 512 KiB. LARGE is page-granular runs; NONE selects no
 * class in maintenance scans. */
enum { CLASSES = 56, LARGE = CLASSES, NONE = CLASSES + 1, FLUSH = NONE + 1 };

/* The largest request served by a fixed class. */
enum { MAX_FIXED = 524288 };

/* Span geometry, in bytes unless a page count. Strides up to SMALL_STRIDE, and
 * those leaving one or two slots per page, keep one page; from BIG_STRIDE a
 * span is at least BIG_SPAN. Up to SHARED_STRIDE a span stays within
 * SHARED_PAGES pages, the longest run that can share a root; a run of
 * ROOT_PAGES pages or more fills a whole root. */
enum {
  SMALL_STRIDE = 256,
  BIG_STRIDE = 2048,
  BIG_SPAN = 131072,
  SHARED_STRIDE = 32768,
  SHARED_PAGES = 64,
  ROOT_PAGES = 512
};

/* Span events (promotions and refills) an empty span is kept after it was last
 * known in use before its pages return to the pool, so alternating size phases
 * reuse their spans. Plain hits keep no count. */
enum { IDLE_EPOCHS = 256 };

/* Every fixed class recycles recent returns: a free pushes the slot on a
 * per-class stack of its owner without touching the span's bitmap, and the next
 * allocation of the class pops it. A cached slot still counts as allocated to
 * its span. A full stack is left alone and the return goes to the bitmap, so
 * longer runs of returns pay only a compare. Depth is bounded in bytes: 64
 * slots through 2 KiB strides, fewer above, and one from 20 KiB, which is all
 * steady allocate-and-return traffic needs.
 *
 * Space is lazy. A thread starts with no stacks; the first return of a class
 * that reaches the bitmap carves that class's stack from the thread's small
 * slot region, and a class that finds the region full simply never recycles. A
 * thread touches memory only for the classes it returns, and its record, region
 * included, is reused by the next thread to register. Each eighth span event
 * halves one class's stack, so an idle class releases its slots; collection and
 * thread exit drain them all. Depth, room and base sit beside the counters
 * every allocation reads. */
enum { SLOTS = 1024 };

typedef struct na_local {
  _Alignas(64) na_owner owner;
  uint32_t epoch;
  uint32_t used_slots; /* Next unassigned slot of the region; starts at one. */
  uint8_t depth[64];
  uint8_t room[64];  /* Stack capacity of each class; zero until first used. */
  uint16_t base[64]; /* First slot of each class; zero until tried. */
  na_block *hot[NONE];
  na_block *ready[LARGE + 1];
  struct na_threads *parent;
  na_block **scan;
  void *slots[SLOTS];
} na_local;

typedef struct na_threads {
  struct na_threads *next;
  _Atomic uint64_t used;
  na_local cells[63];
} na_threads;

_Static_assert(sizeof(na_local) == 9408, "bounded active thread metadata");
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

static void drain(na_local *local);
static void drain_class(na_local *local, uint32_t key, uint32_t keep);

static void *stack_pop(na_local *local, uint32_t key) {
  return local->slots[local->base[key] + --local->depth[key]];
}

static void stack_push(na_local *local, uint32_t key, void *pointer) {
  local->slots[local->base[key] + local->depth[key]++] = pointer;
}

static void leave(void *value) {
  na_local *local = value;
  drain(local);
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
  heap->pool.growth = 8;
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

/* The heap an allocation runs in, creating the process heap on first use. */
static na_heap *acquire(na_heap *heap) {
  heap = heap != NULL ? heap : na_heap_default();
  return heap != NULL ? heap : initialize();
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
  /* Reset the header only: a stacked slot is read below its depth and never
   * otherwise, and a compound literal here would touch the whole record and as
   * much stack. */
  memset(local, 0, offsetof(na_local, slots));
  local->owner.pool = &heap->pool;
  local->parent = group;
  local->used_slots = 1;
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

/* Class geometry. A size class is a key; these functions are its two-way
 * mapping (small_class and class_stride), the shape of its spans (span_pages)
 * and the depth of its recycle stack (stack_limit). */
static __attribute__((always_inline)) inline uint32_t
small_class(uint32_t size) {
  if (size <= 128) {
    return (size - 1U) / 16U;
  }
  uint32_t shift = 31U - (uint32_t)__builtin_clz(size - 1U) - 2U;
  return 4U * shift + ((size - 1U) >> shift) - 16U;
}

static uint32_t class_stride(uint32_t key, size_t page) {
  return key < 8         ? (key + 1U) * 16U
         : key < CLASSES ? (5U + key % 4U) << (key / 4U + 3U)
                         : (uint32_t)page;
}

/* Sixteen slots, at least one page, within the limits named above. The run ends
 * within a page of the last slot, as opening requires. */
static uint32_t span_pages(uint32_t stride, size_t page) {
  size_t bytes =
      stride <= SMALL_STRIDE || page / stride - 1U < 2U ? page : stride * 16U;
  bytes = bytes < BIG_SPAN && stride > BIG_STRIDE ? BIG_SPAN : bytes;
  bytes = bytes < page ? page : bytes;
  bytes = stride <= SHARED_STRIDE && bytes > SHARED_PAGES * page
              ? SHARED_PAGES * page
              : bytes;
  return (uint32_t)((bytes / stride * stride - 1U) / page + 1U);
}

/* Slots of a fixed class's recycle stack, bounded in bytes. */
static uint32_t stack_limit(uint32_t key) {
  uint32_t stride = class_stride(key, 0);
  return stride <= 2048    ? 64
         : stride <= 4096  ? 16
         : stride <= 8192  ? 8
         : stride <= 16384 ? 4
                           : 1;
}

static uint32_t block_class(const na_block *block) {
  return block->span.length == NULL ? small_class(block->stride) : LARGE;
}

static na_block *owned(na_local *local, na_block *block) {
  if (block != NULL) {
    block->key = (uint8_t)block_class(block);
    block->local = local;
    block->ready_next = NULL;
    block->ready_prev = NULL;
    block->used = local->epoch;
    atomic_store_explicit(&block->owner, (uintptr_t)&cache,
                          memory_order_relaxed);
  }
  return block;
}

/* Attach one abandoned span, if there is one, as ours. */
static na_block *adopt(na_local *local) {
  return owned(local, na_owner_adopt(&local->owner));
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

/* Make a span the current one for its class. */
static __attribute__((noinline)) void promote(na_local *local,
                                              na_block *block) {
  unready(block);
  local->hot[block->key] = block;
  block->used = local->epoch;
}

/* Retire an empty span that the caller has unlinked from the lifetime list. */
static void retire(na_local *local, na_block *block) {
  unready(block);
  if (local->hot[block->key] == block) {
    local->hot[block->key] = NULL;
  }
  na_block_retire(block);
}

static __attribute__((noinline)) void ready(na_block *block) {
  na_local *local = block->local;
  uint32_t key = block->key;
  if ((key == LARGE || (key < CLASSES && block->span.hint != 0)) &&
      block != local->hot[key] && block->ready_prev == NULL) {
    na_block **head = &local->ready[key];
    na_block *current = local->hot[key];
    /* Select exactly the span the next fixed refill would choose. */
    if (key < CLASSES && block->span.capacity <= 2 && current != NULL &&
        current->span.hint == 0) {
      promote(local, block);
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
      if (key < CLASSES && block->span.capacity <= 2) {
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
      kind == key && key < NONE ? na_block_take(block, count, alignment) : NULL;
  if (pointer != NULL) {
    promote(local, block);
  }
  if (pointer == NULL && na_block_empty(block)) {
    /* A class keeps its current fixed span, which its hits never refresh. A
     * variable run of a whole root or more is not kept: its pages would be idle
     * until it ages, and it keeps other claims out of a root of its own. */
    bool hot = kind < NONE && local->hot[kind] == block;
    bool big = kind >= CLASSES && (size_t)block->span.capacity * block->stride >
                                      ROOT_PAGES * local->owner.pool->page;
    if (key == FLUSH || big ||
        (!(hot && kind < CLASSES) &&
         local->epoch - block->used >= IDLE_EPOCHS)) {
      *local->scan = next;
      retire(local, block);
      return NULL;
    }
  } else {
    block->used = local->epoch;
  }
  if (pointer == NULL && returned != 0) {
    ready(block);
  }
  local->scan = &block->next;
  return pointer;
}

/* Return every empty span now, ignoring idle age. */
static void flush(na_local *local) {
  drain(local);
  local->scan = &local->owner.blocks;
  while (*local->scan != NULL) {
    (void)inspect(local, FLUSH, 0, 1);
  }
}

/* Take from a queued empty large span that fits. */
static void *ready_large(na_local *local, uint32_t count, uint32_t alignment) {
  void *pointer = NULL;
  while (pointer == NULL && local->ready[LARGE] != NULL) {
    na_block *block = local->ready[LARGE];
    unlink_ready(&local->ready[LARGE], block);
    pointer = na_block_take(block, count, alignment);
    if (pointer != NULL) {
      promote(local, block);
    }
  }
  return pointer;
}

/* Opening a span means pages are wanted: look at a few more spans first. */
static void sweep(na_local *local) {
  for (uint32_t step = 0; step < 4; ++step) {
    if (*local->scan == NULL) {
      local->scan = &local->owner.blocks;
    }
    if (*local->scan != NULL) {
      (void)inspect(local, NONE, 0, 1);
    }
  }
}

static __attribute__((noinline)) void *refill(na_local *local, uint32_t key,
                                              uint32_t pages, uint32_t stride,
                                              uint32_t count,
                                              uint32_t alignment) {
  na_block *block = local->hot[key];
  void *pointer = NULL;
  uint32_t budget = pages;
  if (key == LARGE &&
      (pointer = ready_large(local, count, alignment)) != NULL) {
    return pointer;
  }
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
  while (pointer == NULL && (block = adopt(local)) != NULL) {
    if (block->key == key) {
      pointer = na_block_take(block, count, alignment);
    }
    if (pointer == NULL && na_block_empty(block)) {
      local->owner.blocks = block->next;
      retire(local, block);
    } else if (pointer == NULL) {
      ready(block);
    }
  }
  if (pointer == NULL && pages > SHARED_PAGES) {
    flush(local); /* Runs above 64 pages need a root none of our spans hold. */
  }
  if (pointer == NULL) {
    sweep(local);
    /* Large strides are native pages, so their alignment units are pages. */
    block =
        owned(local, na_owner_open(&local->owner, pages, stride, key == LARGE,
                                   key == LARGE ? alignment : 1));
    pointer = block == NULL ? NULL : na_block_take(block, count, alignment);
  }
  if (pointer != NULL && block != NULL) {
    promote(local, block);
  }
  return pointer;
}

/* Each span event advances the owner's clock; every eighth also looks at one
 * span for retirement or collection and halves one class's stack of recycled
 * slots. Hits never come here. */
static __attribute__((noinline)) void maintain(na_local *local) {
  if (local->scan == NULL || *local->scan == NULL) {
    local->scan = &local->owner.blocks;
  }
  if ((++local->epoch & 7U) != 0) {
    return;
  }
  uint32_t idle = (local->epoch >> 3U) % CLASSES;
  drain_class(local, idle, local->depth[idle] / 2U);
  if (*local->scan != NULL) {
    (void)inspect(local, NONE, 0, 1);
  }
}

/* Continue with known geometry and context; collection and selection stay
 * shared. */
static __attribute__((noinline)) void *supply(na_local *local, uint32_t key,
                                              uint32_t pages, uint32_t stride,
                                              uint32_t count, uint32_t units,
                                              bool exhausted) {
  maintain(local);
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
  if (na_block_refill_fixed(exhausted)) {
    return na_block_take_fixed(exhausted);
  }
  na_block **head = &local->ready[key];
  if (*head != NULL) {
    /* Maintenance may retire spans, so it runs before one is chosen. */
    maintain(local);
    na_block *block = *head;
    if (block != NULL) {
      promote(local, block);
      return na_block_take_fixed(block);
    }
  }
  return supply(local, key,
                span_pages(exhausted->stride, local->owner.pool->page),
                exhausted->stride, 1, 1, true);
}

static void *allocate(na_heap *heap, size_t size, uint32_t key,
                      size_t alignment) {
  heap = acquire(heap);
  if (heap == NULL) {
    return NULL;
  }
  size_t page = heap->pool.page;
  uint32_t stride = class_stride(key, page);
  size_t pages =
      key < LARGE ? span_pages(stride, page) : (size - 1U) / page + 1U;
  if (pages > UINT32_MAX - 63U) {
    errno = ENOMEM;
    return NULL;
  }
  uint32_t count = key < LARGE ? 1 : (uint32_t)((size - 1U) / stride + 1U);
  uint32_t units =
      key < LARGE || alignment <= stride ? 1 : (uint32_t)(alignment / stride);
  na_local *local = current(heap);
  if (local == NULL && (local = enter(heap)) == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  cache.heap = heap;
  cache.local = local;
  return supply(local, key, (uint32_t)pages, stride, count, units, false);
}

/* Empty TLS goes through the shared slow path. */
static na_local *active(na_heap *heap) {
  return heap == NULL ? cache.process : cache.heap == heap ? cache.local : NULL;
}

static __attribute__((always_inline)) inline void *
fixed(na_heap *heap, size_t size, uint32_t key) {
  na_local *local = active(heap);
  if (local != NULL) {
    if (local->depth[key] != 0) {
      return stack_pop(local, key);
    }
    na_block *block = local->hot[key];
    /* One native page and strides >= 16 fit the 4096-slot summary. */
    if (block != NULL) {
      void *pointer = na_block_take_fixed(block);
      if (pointer != NULL) {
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
  __builtin_assume(size > 128);
  if (size > MAX_FIXED) {
    return allocate(heap, size, LARGE, 1);
  }
  return fixed(heap, size, small_class((uint32_t)size));
}

void *na_heap_alloc(na_heap *heap, size_t size) {
  if (size > 128) {
    return larger(heap, size);
  }
  size = size == 0 ? 1 : size;
  return fixed(heap, size, small_class((uint32_t)size));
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
  if (size <= MAX_FIXED && alignment <= 2048) {
    return na_heap_alloc(heap, na_round(size, alignment));
  }
  heap = acquire(heap);
  if (heap == NULL) {
    return NULL;
  }
  if (alignment / heap->pool.page > UINT32_MAX) {
    errno = ENOMEM;
    return NULL;
  }
  return allocate(heap, size, LARGE, alignment);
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

/* Find the span of a live pointer. A hit in the cached root needs no index;
 * otherwise the pool's index is searched and, if asked, becomes the cache. */
static na_block *lookup(const na_pool *pool, bool refresh,
                        const void *pointer) {
  uintptr_t offset = (uintptr_t)pointer - cache.base;
  if (offset < cache.bytes) {
    return cached_block(offset);
  }
  na_root *root = na_root_find(pool, pointer);
  if (refresh && root != NULL) {
    cache.base = (uintptr_t)root->data;
    cache.bytes = (size_t)root->capacity * root->page;
    cache.routes = root->route;
    cache.shift = root->page_shift;
  }
  return na_block_at(root, pointer);
}

/* The pool of an explicit heap, or of the process heap for NULL. */
static const na_pool *pool_of(const na_heap *heap) {
  return &(heap != NULL ? heap : na_heap_default())->pool;
}

size_t na_heap_usable_size(const na_heap *heap, const void *pointer) {
  if (pointer == NULL) {
    return 0;
  }
  na_block *block = lookup(pool_of(heap), current(heap) != NULL, pointer);
  return (size_t)block->stride *
         (block->span.length == NULL
              ? 1U
              : block->span.length[na_block_slot(block, pointer)]);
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

/* Return a slot to its span's bitmap; the caller owns the span. */
static void give_local(na_block *block, void *pointer) {
  uint32_t first = na_block_slot(block, pointer);
  if (block->key < LARGE) {
    bool full = block->span.hint == 0;
    na_give_fixed(&block->span, (uint64_t *)(block + 1), first);
    if (full) {
      ready(block);
    }
  } else {
    na_give(&block->span, (uint64_t *)(block + 1), first);
    ready(block);
  }
}

static __attribute__((noinline)) void drain_class(na_local *local, uint32_t key,
                                                  uint32_t keep) {
  while (local->depth[key] > keep) {
    void *pointer = stack_pop(local, key);
    give_local(lookup(local->owner.pool, false, pointer), pointer);
  }
}

static void drain(na_local *local) {
  uint64_t words[8];
  memcpy(words, local->depth, sizeof words);
  if ((words[0] | words[1] | words[2] | words[3] | words[4] | words[5] |
       words[6] | words[7]) == 0) {
    return; /* Nothing is cached: the usual case when a big span opens. */
  }
#pragma nounroll
  for (uint32_t key = 0; key < CLASSES; ++key) {
    drain_class(local, key, 0);
  }
}

/* Give a class its stack out of the thread's slot region, once. */
static __attribute__((noinline)) void activate(na_local *local, uint32_t key) {
  uint32_t want = stack_limit(key);
  if (local->used_slots + want <= SLOTS) {
    local->base[key] = (uint16_t)local->used_slots;
    local->used_slots += want;
    local->room[key] = (uint8_t)want;
  } else {
    local->base[key] = UINT16_MAX;
  }
}

static __attribute__((noinline)) void
release_block(na_block *block, void *pointer, uintptr_t owner) {
  if (atomic_load_explicit(&block->owner, memory_order_relaxed) != owner) {
    na_post(&block->span, na_block_slot(block, pointer));
  } else {
    na_local *local = block->local;
    uint32_t key = block->key;
    if (local->depth[key] < local->room[key]) {
      stack_push(local, key, pointer);
    } else {
      if (local->base[key] == 0 && key < CLASSES) {
        activate(local, key);
      }
      give_local(block, pointer);
    }
  }
}

static __attribute__((noinline)) void release_slow(na_heap *heap,
                                                   void *pointer) {
  release_block(lookup(pool_of(heap), current(heap) != NULL, pointer), pointer,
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
  if (local != NULL) {
    while ((block = adopt(local)) != NULL) {
      ready(block);
    }
  } else {
    while (na_owner_adopt(owner) != NULL) {
    }
  }
  if (local == NULL) {
    na_owner_exit(owner);
  } else {
    flush(local);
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
