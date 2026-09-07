#ifndef NALLOC_OWNER_H
#define NALLOC_OWNER_H
#include "block.h"

/* One thread at a time owns this record, initialized as { .pool = &pool }.
 * Open/adopt attach spans; only collect/exit may close or detach them.
 * Collect invalidates empty span handles. Live allocations protect theirs.
 * Call exit before the record's lifetime ends, including thread cleanup.
 * Exit closes empty spans and abandons live ones without retaining this record.
 * Open alignment is in native pages. This low-level record does not register
 * TLS or select sizes. */
typedef struct {
  na_pool *pool;
  na_block *blocks;
} na_owner;

na_block *na_owner_open(na_owner *owner, uint32_t pages, uint32_t stride,
                        bool variable, uint32_t alignment);
na_block *na_owner_adopt(na_owner *owner);
void na_owner_collect(na_owner *owner);
void na_owner_exit(na_owner *owner);
#endif
