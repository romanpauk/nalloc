#ifndef NALLOC_BLOCK_H
#define NALLOC_BLOCK_H
#include "pages.h"
#include "range.h"

/* Explicit-owner span integration. One owner opens/takes/gives/collects/closes;
 * other threads only post valid allocation starts, with client synchronization.
 * Find accepts pointers within live objects. It does not pin a stale pointer.
 * Closing may reuse this descriptor immediately: no block access after success.
 * stride is at least 16 bytes with odd factor 1, 3, 5 or 7, and leaves under a
 * native page of the run unused. This makes the
 * backing run recoverable from capacity and stride without storing a second
 * size. Open alignment is in native pages. Take alignment is in units: fixed
 * slots align relative to the span start; variable units align in the address
 * space (their stride must be a power of two). No public malloc ABI. */
typedef struct na_block {
  _Alignas(64) na_span span;
  unsigned char *data;
  _Atomic uintptr_t owner; /* Owning TLS address; zero while abandoned. */
  uint32_t stride;
  uint32_t inverse;
  uint8_t shift;
  uint8_t key;
  uint32_t used; /* Owner epoch when last known in use. */
  na_root *root;
  struct na_block *next; /* Owner-only lifetime list. */
  struct na_local *local;
  struct na_block *ready_next;
  struct na_block *ready_prev;
} na_block;

na_block *na_block_open(na_pool *pool, uint32_t pages, uint32_t stride,
                        bool variable, uint32_t alignment);
void *na_block_take(na_block *block, uint32_t count, uint32_t alignment);
/* Initialized fixed block with capacity <= 4096. */
void *na_block_take_fixed(na_block *block);
/* After take_fixed misses, reach free slots in another word of a wide span. */
bool na_block_refill_fixed(na_block *block);
/* Exact byte offset of an allocation start; supported stride and quotient
 * <= UINT32_MAX. Shifts and modular inverses recover the unit without division.
 */
uint32_t na_block_index(size_t offset, const na_block *block);
/* Unit index of an allocation start within its span. */
static inline uint32_t na_block_slot(const na_block *block,
                                     const void *pointer) {
  return na_block_index((size_t)((const unsigned char *)pointer - block->data),
                        block);
}
void na_block_give(na_block *block, void *pointer);
na_block *na_block_find(const na_pool *pool, const void *pointer);
/* Root is NULL or the stable root containing pointer; rereads current routing.
 */
na_block *na_block_at(na_root *root, const void *pointer);
void na_block_post(const na_pool *pool, void *pointer);
uint32_t na_block_collect(na_block *block);
bool na_block_empty(const na_block *block);
bool na_block_close(na_block *block);
/* Owner has established emptiness; final descriptor access, as in close.
 * Returns backing without collecting or checking again. */
void na_block_retire(na_block *block);
/* Abandon is the former owner's final access. Adopt exclusively claims a span
 * before reading any recyclable metadata; it may return an undrained span.
 * Caller detaches from its old list before abandon and links after adoption. */
void na_block_abandon(na_block *block);
na_block *na_block_adopt(na_pool *pool);
#endif
