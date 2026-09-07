#define _GNU_SOURCE
#include "pages.h"
#include "range.h"

#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>

_Static_assert(sizeof(na_root) == 64, "one cache line before atomic page map");

static size_t rounded(size_t bytes, size_t alignment) {
  return (bytes + alignment - 1U) & ~(alignment - 1U);
}

static uint64_t mask(uint32_t count) { return UINT64_MAX >> (64U - count); }

static size_t meta_bytes(const na_root *root) {
  return rounded(sizeof(*root) + root->capacity / 64U * sizeof(uint64_t),
                 root->page);
}

/* Both maps have native-page guards. Trimming alignment padding keeps the
 * retained reservation to body + two guards, without touching any body page. */
static void *map(size_t bytes, size_t alignment, size_t page, bool huge) {
  size_t total = bytes + alignment + 2U * page;
  unsigned char *base =
      mmap(NULL, total, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) {
    return NULL;
  }
  unsigned char *body =
      (unsigned char *)rounded((uintptr_t)base + page, alignment);
  if (mprotect(body, bytes, PROT_READ | PROT_WRITE) != 0 ||
      (!huge && madvise(body, bytes, MADV_NOHUGEPAGE) != 0)) {
    int error = errno;
    (void)munmap(base, total);
    errno = error;
    return NULL;
  }
  size_t prefix = (size_t)(body - page - base);
  size_t suffix = total - prefix - bytes - 2U * page;
  if (prefix != 0 && munmap(base, prefix) != 0) {
    int error = errno;
    (void)munmap(base, total);
    errno = error;
    return NULL;
  }
  if (suffix != 0 && munmap(body + bytes + page, suffix) != 0) {
    int error = errno;
    (void)munmap(base + prefix, total - prefix);
    errno = error;
    return NULL;
  }
  if (huge) {
    (void)madvise(body, bytes, MADV_HUGEPAGE); /* Advice may fall back. */
  }
  return body;
}

static void unmap(void *body, size_t bytes, size_t page) {
  (void)munmap((unsigned char *)body - page, bytes + 2U * page);
}

bool na_pages_init(na_pool *pool, bool huge) {
  long page = sysconf(_SC_PAGESIZE);
  _Atomic uint64_t word = 0;
  atomic_init(&pool->roots, NULL);
  if (page < 4096 || page > 65536 || (page & (page - 1)) != 0 ||
      !atomic_is_lock_free(&word) || !atomic_is_lock_free(&pool->roots)) {
    errno = ENOTSUP;
    return false;
  }
  pool->page = (size_t)page;
  pool->huge = huge;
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

static uint32_t claim(na_root *root, uint32_t count, uint32_t alignment) {
  uint32_t first =
      (uint32_t)(0U - (uintptr_t)root->data / root->page) & (alignment - 1U);
  if (count > root->capacity || first > root->capacity - count) {
    return root->capacity;
  }
  if (count > 64) {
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
    return first;
  }
  if (!reference(root)) {
    return root->capacity;
  }
  uint32_t step = alignment > 64 ? alignment / 64U : 1U;
  for (uint32_t word = first / 64U; word < root->capacity / 64U; word += step) {
    uint64_t used =
        atomic_load_explicit(&root->used[word], memory_order_relaxed);
    while (used != UINT64_MAX) {
      uint32_t bit = na_find(&used, 64, count, alignment < 64 ? alignment : 64,
                             (uint32_t)__builtin_ctzll(~used));
      if (bit == 64) {
        break;
      }
      if (atomic_compare_exchange_weak_explicit(
              &root->used[word], &used, used | (mask(count) << bit),
              memory_order_acquire, memory_order_relaxed)) {
        return word * 64U + bit;
      }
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
  for (na_root *root = head; root != NULL; root = root->next) {
    uint32_t first = claim(root, count, alignment);
    if (first != root->capacity) {
      return (na_pages){root, first, count};
    }
  }
  size_t quantum = 2U * 1024U * 1024U;
  if (quantum < 64U * pool->page) {
    quantum = 64U * pool->page;
  }
  size_t bytes = rounded((size_t)count * pool->page, quantum);
  if (bytes / pool->page > UINT32_MAX - 63U) {
    errno = EINVAL;
    return (na_pages){0};
  }
  size_t align = (size_t)alignment * pool->page;
  if (align < quantum) {
    align = quantum;
  }
  size_t metadata =
      rounded(sizeof(na_root) + bytes / pool->page / 64U * 8U, pool->page);
  na_root *root = map(metadata, pool->page, pool->page, false);
  if (root == NULL) {
    return (na_pages){0};
  }
  root->data = map(bytes, align, pool->page, pool->huge);
  if (root->data == NULL) {
    int error = errno;
    unmap(root, metadata, pool->page);
    errno = error;
    return (na_pages){0};
  }
  root->page = pool->page;
  root->capacity = (uint32_t)(bytes / pool->page);
  atomic_init(&root->refs, 0);
  for (uint32_t word = 0; word < root->capacity / 64U; ++word) {
    atomic_init(&root->used[word], 0);
  }
  uint32_t first = claim(root, count, alignment);
  do {
    root->next = head;
  } while (!atomic_compare_exchange_weak_explicit(
      &pool->roots, &head, root, memory_order_release, memory_order_relaxed));
  return (na_pages){root, first, count};
}

void *na_pages_data(na_pages run) {
  return run.root->data + (size_t)run.first * run.root->page;
}

void na_pages_give(na_pages run) {
  while (run.count != 0) {
    uint32_t n = 64U - run.first % 64U;
    if (n > run.count) {
      n = run.count;
    }
    atomic_fetch_and_explicit(&run.root->used[run.first / 64U],
                              ~(mask(n) << (run.first % 64U)),
                              memory_order_release);
    run.first += n;
    run.count -= n;
  }
  release(run.root);
}

size_t na_pages_trim(na_pool *pool) {
  size_t discarded = 0;
  na_root *root = atomic_load_explicit(&pool->roots, memory_order_acquire);
  for (; root != NULL; root = root->next) {
    if (!reference(root)) {
      continue;
    }
    for (uint32_t word = 0; word < root->capacity / 64U; ++word) {
      uint64_t used =
          atomic_load_explicit(&root->used[word], memory_order_relaxed);
      while (used != UINT64_MAX &&
             !atomic_compare_exchange_weak_explicit(
                 &root->used[word], &used, UINT64_MAX, memory_order_acquire,
                 memory_order_relaxed)) {
      }
      uint64_t free = ~used;
      while (free != 0) {
        uint32_t bit = (uint32_t)__builtin_ctzll(free);
        uint64_t tail = ~(free >> bit);
        uint32_t n = tail == 0 ? 64U : (uint32_t)__builtin_ctzll(tail);
        void *data = root->data + ((size_t)word * 64U + bit) * root->page;
        if (madvise(data, (size_t)n * root->page, MADV_DONTNEED) == 0) {
          discarded += n;
        }
        free &= ~(mask(n) << bit);
      }
      atomic_fetch_and_explicit(&root->used[word], used, memory_order_release);
    }
    release(root);
  }
  return discarded;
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
    unmap(head->data, (size_t)head->capacity * head->page, head->page);
    unmap(head, meta_bytes(head), head->page);
    head = next;
  }
  atomic_store_explicit(&pool->roots, NULL, memory_order_relaxed);
  return true;
}
