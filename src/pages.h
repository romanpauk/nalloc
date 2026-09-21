#ifndef NALLOC_PAGES_H
#define NALLOC_PAGES_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Internal Linux provider: keep the pool at a stable address. Root addresses,
 * geometry and links stay stable until quiescent destroy. refs counts both live
 * runs and in-flight operations; UINT64_MAX means exclusive. No peer waits on
 * exclusivity. Only the provider may modify these fields after initialization.
 */
typedef struct na_root {
  struct na_root *next;
  unsigned char *data;
  size_t page;
  uint32_t capacity;
  uint16_t slot_size;
  uint8_t page_shift;
  uint8_t dedicated; /* Made for a run above 64 pages in a growing pool. */
  _Atomic uint64_t refs;
  _Atomic(struct na_block *) *route;
  unsigned char *slots;
  struct na_pool *pool;
  _Alignas(64) _Atomic uint64_t used[];
} na_root;

/* Immutable geometry, including for bounds checks outside the root. */
static inline size_t na_root_page(const na_root *root, const void *pointer) {
  return ((uintptr_t)pointer - (uintptr_t)root->data) >> root->page_shift;
}

static inline bool na_root_contains(const na_root *root, const void *pointer) {
  return root != NULL && na_root_page(root, pointer) < root->capacity;
}

/* Stable control bits, one per span's first page. They outlive recycled slots.
 * The block layer alone publishes/claims abandoned spans through this map. */
static inline _Atomic uint64_t *na_abandoned(na_root *root) {
  return root->used + root->capacity / 64U;
}

static inline _Atomic uint64_t *na_warm(na_root *root) {
  return na_abandoned(root) + root->capacity / 64U;
}

typedef struct na_pool {
  _Atomic(na_root *) roots;
  _Atomic(struct na_index *) index;
  size_t page;
  bool huge;
  /* 2-MiB quanta in a new root for runs of at most 64 pages; fewer, larger
   * roots keep one cached routing range useful. Set before first use. */
  uint32_t growth;
  /* Native-page budget; configure only with allocator quiescent. */
  size_t retain_limit;
  /* Free warm pages plus credits awaiting publication. */
  _Atomic size_t retained;
  /* Block layer counts pending publications and unadopted spans. */
  _Atomic size_t abandoned;
} na_pool;

/* Tokens may be transferred to another thread with client synchronization.
 * Give exactly once; it is the last use of that token and its payload. */
typedef struct {
  na_root *root;
  uint32_t first;
  uint32_t count;
} na_pages;

/* Per-payload-page metadata reservation. Fixed minimum stride is 16 bytes;
 * separate cache lines for local and returned maps. Variable spans may use
 * the combined reservation of all their pages for their length table. */
static inline size_t na_slot_size(size_t page) {
  return 128U + 2U * (page / 128U < 64U ? 64U : page / 128U);
}

bool na_pages_init(na_pool *pool, bool huge);
na_pages na_pages_take(na_pool *pool, uint32_t count, uint32_t alignment);
void *na_pages_data(na_pages run);
void na_pages_give(na_pages run);
/* Trim claims free pages before discarding them, including in partial roots.
 * Returns pages successfully advised, not bytes that were previously resident.
 * Force trim includes untouched free pages. Metadata discard is best effort. */
size_t na_pages_trim(na_pool *pool);
/* Quiescent configuration: floor bytes to native pages; SIZE_MAX retains all.
 * Give keeps backing within this budget, discarding excess before publication.
 * Counts potentially resident free payload, not RSS or pages in live spans.
 * Advice failure retains backing above budget; calling again retries it. */
void na_pages_retain(na_pool *pool, size_t bytes);
/* No concurrent calls allowed. EBUSY leaves the pool intact if runs are live.
 */
bool na_pages_destroy(na_pool *pool);

#endif
