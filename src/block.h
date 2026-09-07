#ifndef NALLOC_BLOCK_H
#define NALLOC_BLOCK_H
#include "pages.h"
#include "range.h"

/* Explicit-owner span integration. One owner opens/takes/gives/collects/closes;
 * other threads only post valid allocation starts, with client synchronization.
 * Find accepts pointers within live objects. It does not pin a stale pointer.
 * Closing may reuse this descriptor immediately: no block access after success.
 * stride is 16..native_page bytes. This makes the backing run recoverable from
 * capacity and stride without storing a second size. Open alignment is in
 * native pages. Take alignment is in units: fixed slots align relative to
 * the span start; variable units align in the address space (their stride
 * must be a power of two). No public malloc ABI. */
typedef struct na_block {
  na_span span;
  na_root *root;
  unsigned char *data;
  struct na_block *next; /* Owner-only list; never follow before adoption. */
  uint32_t stride;
  uint32_t live;
} na_block;

na_block *na_block_open(na_pool *pool, uint32_t pages, uint32_t stride,
                        bool variable, uint32_t alignment);
void *na_block_take(na_block *block, uint32_t count, uint32_t alignment);
void na_block_give(na_block *block, void *pointer);
na_block *na_block_find(const na_pool *pool, const void *pointer);
void na_block_post(const na_pool *pool, void *pointer);
uint32_t na_block_collect(na_block *block);
bool na_block_close(na_block *block);
/* Abandon is the former owner's final access. Adopt exclusively claims a span
 * before reading any recyclable metadata; it may return an undrained span.
 * Caller detaches from its old list before abandon and links after adoption. */
void na_block_abandon(na_block *block);
na_block *na_block_adopt(na_pool *pool);
#endif
