#ifndef NALLOC_INDEX_H
#define NALLOC_INDEX_H
#include "pages.h"

enum { NA_BUCKETS = 512, NA_ROOT_SHIFT = 21 };
typedef struct na_link {
  struct na_link *next;
  na_root *root;
} na_link;
typedef struct na_index {
  _Atomic(na_link *) buckets[NA_BUCKETS];
} na_index;

/* Links live in root metadata and stay immutable after release publication.
 * One per 2-MiB payload quantum; root intervals may cover several quanta. */
static inline size_t na_links_count(const na_root *root) {
  return ((size_t)root->capacity * root->page) >> NA_ROOT_SHIFT;
}
static inline na_link *na_links(na_root *root) {
  return (na_link *)(na_abandoned(root) + root->capacity / 64U);
}
bool na_index_add(na_pool *pool, na_root *root);
na_root *na_root_find(const na_pool *pool, const void *pointer);
void na_index_destroy(na_pool *pool);
#endif
