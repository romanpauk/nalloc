#ifndef NALLOC_PAGES_H
#define NALLOC_PAGES_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Internal Linux page provider, not an unsized allocation API. Root addresses,
 * geometry and links stay stable until quiescent destroy. refs counts both live
 * runs and in-flight operations; UINT64_MAX means exclusive. No peer waits on
 * exclusivity. Only the provider may modify these fields after initialization.
 */
typedef struct na_root {
  struct na_root *next;
  unsigned char *data;
  size_t page;
  uint32_t capacity;
  _Atomic uint64_t refs;
  _Alignas(64) _Atomic uint64_t used[];
} na_root;

typedef struct {
  _Atomic(na_root *) roots;
  size_t page;
  bool huge;
} na_pool;

/* Tokens may be transferred to another thread with client synchronization.
 * Give exactly once; it is the last use of that token and its payload. */
typedef struct {
  na_root *root;
  uint32_t first;
  uint32_t count;
} na_pages;

bool na_pages_init(na_pool *pool, bool huge);
na_pages na_pages_take(na_pool *pool, uint32_t count, uint32_t alignment);
void *na_pages_data(na_pages run);
void na_pages_give(na_pages run);
/* Trim claims free pages before discarding them, including in partial roots.
 * Returns pages successfully advised, not bytes that were previously resident.
 * Returns retain payload without discard. There is no automatic budget yet. */
size_t na_pages_trim(na_pool *pool);
/* No concurrent calls allowed. EBUSY leaves the pool intact if runs are live.
 */
bool na_pages_destroy(na_pool *pool);

#endif
