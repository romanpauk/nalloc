#define _GNU_SOURCE
#include "pages.h"
#include "index.h"
#include "range.h"
#include "vm.h"

#include <errno.h>
#include <sys/mman.h>

_Static_assert(sizeof(na_root) == 64, "one cache line before atomic page map");

static uint64_t mask(uint32_t count) {
  return count == 0 ? 0 : UINT64_MAX >> (64U - count);
}

static size_t meta_bytes(const na_root *root) {
  size_t prefix = sizeof(*root) + root->capacity / 64U * 3U * sizeof(uint64_t) +
                  na_links_count(root) * sizeof(na_link) +
                  (size_t)root->capacity * sizeof(*root->route);
  return na_round(na_round(prefix, root->page) +
                      (size_t)root->capacity * root->slot_size,
                  root->page);
}

bool na_pages_init(na_pool *pool, bool huge) {
  size_t page = na_vm_page();
  _Atomic uint64_t word = 0;
  atomic_init(&pool->roots, NULL);
  atomic_init(&pool->index, NULL);
  if (page == 0 || !atomic_is_lock_free(&word) ||
      !atomic_is_lock_free(&pool->roots)) {
    errno = ENOTSUP;
    return false;
  }
  pool->page = page;
  pool->huge = huge;
  pool->growth = 1;
  pool->retain_limit = SIZE_MAX / pool->page;
  atomic_init(&pool->retained, 0);
  atomic_init(&pool->abandoned, 0);
  return true;
}

static bool reference(na_root *root) {
  uint64_t refs = atomic_load_explicit(&root->refs, memory_order_relaxed);
  while (refs < UINT64_MAX - 1U) {
    if (atomic_compare_exchange_weak_explicit(&root->refs, &refs, refs + 1U,
                                              memory_order_acquire,
                                              memory_order_relaxed)) {
      return true;
    }
  }
  return false;
}

static void release(na_root *root) {
  /* Last mutable-state access for this claim; immutable links stay valid. */
  atomic_fetch_sub_explicit(&root->refs, 1, memory_order_release);
}

/* Update only owned bits. Acquire on the page claim observes prior credits;
 * release on clear publishes warm/credit changes before anyone can reuse them.
 */
static uint32_t update(_Atomic uint64_t *map, uint32_t first, uint32_t count,
                       bool set) {
  uint32_t old_count = 0;
  while (count != 0) {
    uint32_t n = count < 64U - first % 64U ? count : 64U - first % 64U;
    uint64_t bits = mask(n) << (first % 64U);
    uint64_t old = set ? atomic_fetch_or_explicit(&map[first / 64U], bits,
                                                  memory_order_relaxed)
                       : atomic_fetch_and_explicit(&map[first / 64U], ~bits,
                                                   memory_order_release);
    old_count += (uint32_t)__builtin_popcountll(old & bits);
    first += n;
    count -= n;
  }
  return old_count;
}

static uint32_t acquired(na_root *root, uint32_t first, uint32_t count) {
  uint32_t cached = update(na_warm(root), first, count, true);
  if (cached != 0) {
    atomic_fetch_sub_explicit(&root->pool->retained, cached,
                              memory_order_relaxed);
  }
  return first;
}

static bool warm_run(na_root *root, uint32_t first, uint32_t count) {
  for (uint32_t left = count, word = first / 64U; left != 0; ++word) {
    uint32_t n = left < 64 ? left : 64;
    if ((atomic_load_explicit(&na_warm(root)[word], memory_order_relaxed) &
         mask(n)) != mask(n)) {
      return false;
    }
    left -= n;
  }
  return true;
}

static uint32_t claim(na_root *root, uint32_t count, uint32_t alignment,
                      bool warm) {
  uint32_t first =
      (uint32_t)(0U - (uintptr_t)root->data / root->page) & (alignment - 1U);
  if (count > root->capacity || first > root->capacity - count) {
    return root->capacity;
  }
  if (count > 64) {
    if (warm && !warm_run(root, first, count)) {
      return root->capacity;
    }
    uint64_t empty = 0;
    if (!atomic_compare_exchange_strong_explicit(
            &root->refs, &empty, UINT64_MAX, memory_order_acquire,
            memory_order_relaxed)) {
      return root->capacity;
    }
    /* Exclusivity proves every page bit is zero. Alignment above 64 places
     * first at a word boundary; smaller alignments place it at zero. */
    for (uint32_t left = count, word = first / 64U; left != 0; ++word) {
      uint32_t n = left < 64 ? left : 64;
      atomic_store_explicit(&root->used[word], mask(n), memory_order_relaxed);
      left -= n;
    }
    atomic_store_explicit(&root->refs, 1, memory_order_release);
    return acquired(root, first, count);
  }
  if (!reference(root)) {
    return root->capacity;
  }
  uint32_t step = alignment > 64 ? alignment / 64U : 1U;
  for (uint32_t word = first / 64U; word < root->capacity / 64U; word += step) {
    uint32_t bit = na_reserve(
        &root->used[word], count, alignment < 64 ? alignment : 64,
        warm ? atomic_load_explicit(&na_warm(root)[word], memory_order_relaxed)
             : UINT64_MAX);
    if (bit != 64) {
      return acquired(root, word * 64U + bit, count);
    }
  }
  release(root);
  return root->capacity;
}

na_pages na_pages_take(na_pool *pool, uint32_t count, uint32_t alignment) {
  if (count == 0 || count > UINT32_MAX - 63U || alignment == 0 ||
      (alignment & (alignment - 1U)) != 0) {
    errno = EINVAL;
    return (na_pages){0};
  }
  na_root *head = atomic_load_explicit(&pool->roots, memory_order_acquire);
  for (unsigned pass = 0; pass < 2; ++pass) {
    for (na_root *root = head; root != NULL; root = root->next) {
      if (root->dedicated && count <= 64) {
        continue; /* Keep small spans in few roots for the routing cache. */
      }
      uint32_t first = claim(root, count, alignment, pass == 0);
      if (first != root->capacity) {
        return (na_pages){root, first, count};
      }
    }
  }
  size_t quantum = 2U * 1024U * 1024U;
  if (quantum < 64U * pool->page) {
    quantum = 64U * pool->page;
  }
  size_t bytes = na_round((size_t)count * pool->page,
                          count <= 64 ? pool->growth * quantum : quantum);
  if (bytes / pool->page > UINT32_MAX - 63U) {
    errno = EINVAL;
    return (na_pages){0};
  }
  size_t align = (size_t)alignment * pool->page;
  if (align < quantum) {
    align = quantum;
  }
  na_root geometry = {.page = pool->page,
                      .capacity = (uint32_t)(bytes / pool->page),
                      .slot_size = (uint16_t)na_slot_size(pool->page)};
  size_t metadata = meta_bytes(&geometry);
  na_root *root = na_vm_map(metadata, pool->page, pool->page, false);
  if (root == NULL) {
    return (na_pages){0};
  }
  root->data = na_vm_map(bytes, align, pool->page, pool->huge);
  if (root->data == NULL) {
    int error = errno;
    na_vm_unmap(root, metadata, pool->page);
    errno = error;
    return (na_pages){0};
  }
  root->page = pool->page;
  root->slot_size = geometry.slot_size;
  root->page_shift = (uint8_t)__builtin_ctzll(pool->page);
  root->dedicated = pool->growth > 1 && count > 64;
  root->pool = pool;
  root->capacity = (uint32_t)(bytes / pool->page);
  atomic_init(&root->refs, 0);
  for (uint32_t word = 0; word < root->capacity / 64U; ++word) {
    atomic_init(&root->used[word], 0);
    atomic_init(&na_abandoned(root)[word], 0);
    atomic_init(&na_warm(root)[word], 0);
  }
  root->route =
      (_Atomic(struct na_block *) *)(na_links(root) + na_links_count(root));
  root->slots = (unsigned char *)na_round(
      (uintptr_t)(root->route + root->capacity), pool->page);
  /* Routes start null: the mapping is fresh anonymous memory, and leaving it
   * untouched keeps a large root's table out of RSS until spans use it. */
  if (!na_index_add(pool, root)) {
    int error = errno;
    na_vm_unmap(root->data, bytes, pool->page);
    na_vm_unmap(root, metadata, pool->page);
    errno = error;
    return (na_pages){0};
  }
  uint32_t first = claim(root, count, alignment, false);
  do {
    root->next = head;
  } while (!atomic_compare_exchange_weak_explicit(
      &pool->roots, &head, root, memory_order_release, memory_order_relaxed));
  return (na_pages){root, first, count};
}

void *na_pages_data(na_pages run) {
  return run.root->data + (size_t)run.first * run.root->page;
}

/* Shared discard for both return and trim, always before page publication. */
static uint32_t discard(na_root *root, uint32_t first, uint32_t count) {
  void *data = root->data + (size_t)first * root->page;
  uint32_t done = 0;
  if (madvise(data, (size_t)count * root->page, MADV_DONTNEED) == 0) {
    (void)update(na_warm(root), first, count, false);
    done = count;
  }
  size_t stride = root->slot_size;
  uintptr_t begin =
      na_round((uintptr_t)root->slots + (size_t)first * stride, root->page);
  uintptr_t end = ((uintptr_t)root->slots + ((size_t)first + count) * stride) &
                  ~(root->page - 1U);
  if (end > begin) {
    (void)madvise((void *)begin, end - begin, MADV_DONTNEED);
  }
  return done;
}

static uint32_t retain(na_pool *pool, uint32_t count) {
  size_t held = atomic_load_explicit(&pool->retained, memory_order_relaxed);
  for (;;) {
    size_t room = held < pool->retain_limit ? pool->retain_limit - held : 0;
    uint32_t keep = room < count ? (uint32_t)room : count;
    if (keep == 0 || atomic_compare_exchange_weak_explicit(
                         &pool->retained, &held, held + keep,
                         memory_order_relaxed, memory_order_relaxed)) {
      return keep;
    }
  }
}

void na_pages_give(na_pages run) {
  uint32_t keep = retain(run.root->pool, run.count);
  if (keep != run.count) {
    uint32_t failed = run.count - keep -
                      discard(run.root, run.first + keep, run.count - keep);
    if (failed != 0) {
      atomic_fetch_add_explicit(&run.root->pool->retained, failed,
                                memory_order_relaxed);
    }
  }
  (void)update(run.root->used, run.first, run.count, false);
  release(run.root);
}

static uint64_t trim_bits(na_root *root, uint32_t word, uint64_t used,
                          bool force) {
  uint64_t bits = ~used;
  if (!force) {
    size_t held =
        atomic_load_explicit(&root->pool->retained, memory_order_relaxed);
    size_t count =
        held > root->pool->retain_limit ? held - root->pool->retain_limit : 0;
    bits &= atomic_load_explicit(&na_warm(root)[word], memory_order_relaxed);
    while ((size_t)__builtin_popcountll(bits) > count) {
      bits &= bits - 1U; /* Keep low pages, where allocation searches first. */
    }
  }
  return bits;
}

static size_t trim(na_pool *pool, bool force) {
  size_t discarded = 0;
  na_root *root = atomic_load_explicit(&pool->roots, memory_order_acquire);
  for (; root != NULL; root = root->next) {
    if (!reference(root)) {
      continue;
    }
    for (uint32_t word = 0; word < root->capacity / 64U; ++word) {
      uint64_t used =
          atomic_load_explicit(&root->used[word], memory_order_relaxed);
      uint64_t free;
      do {
        free = trim_bits(root, word, used, force);
      } while (free != 0 && !atomic_compare_exchange_weak_explicit(
                                &root->used[word], &used, used | free,
                                memory_order_acquire, memory_order_relaxed));
      if (free == 0) {
        continue;
      }
      uint64_t claimed = free;
      uint64_t cached =
          atomic_load_explicit(&na_warm(root)[word], memory_order_relaxed) &
          free;
      if (cached != 0) {
        atomic_fetch_sub_explicit(&pool->retained,
                                  (size_t)__builtin_popcountll(cached),
                                  memory_order_relaxed);
      }
      while (free != 0) {
        uint32_t bit = (uint32_t)__builtin_ctzll(free);
        uint64_t tail = ~(free >> bit);
        uint32_t n = tail == 0 ? 64U : (uint32_t)__builtin_ctzll(tail);
        discarded += discard(root, word * 64U + bit, n);
        free &= ~(mask(n) << bit);
      }
      cached =
          atomic_load_explicit(&na_warm(root)[word], memory_order_relaxed) &
          claimed;
      if (cached != 0) {
        atomic_fetch_add_explicit(&pool->retained,
                                  (size_t)__builtin_popcountll(cached),
                                  memory_order_relaxed);
      }
      atomic_fetch_and_explicit(&root->used[word], ~claimed,
                                memory_order_release);
    }
    release(root);
  }
  return discarded;
}

size_t na_pages_trim(na_pool *pool) { return trim(pool, true); }
void na_pages_retain(na_pool *pool, size_t bytes) {
  pool->retain_limit = bytes / pool->page;
  (void)trim(pool, false);
}

bool na_pages_destroy(na_pool *pool) {
  na_root *head = atomic_load_explicit(&pool->roots, memory_order_relaxed);
  for (na_root *root = head; root != NULL; root = root->next) {
    if (atomic_load_explicit(&root->refs, memory_order_relaxed) != 0) {
      errno = EBUSY;
      return false;
    }
  }
  while (head != NULL) {
    na_root *next = head->next;
    na_vm_unmap(head->data, (size_t)head->capacity * head->page, head->page);
    na_vm_unmap(head, meta_bytes(head), head->page);
    head = next;
  }
  na_index_destroy(pool);
  atomic_store_explicit(&pool->roots, NULL, memory_order_relaxed);
  atomic_store_explicit(&pool->retained, 0, memory_order_relaxed);
  return true;
}
