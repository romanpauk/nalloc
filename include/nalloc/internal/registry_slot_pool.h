#ifndef NALLOC_INTERNAL_REGISTRY_SLOT_POOL_H
#define NALLOC_INTERNAL_REGISTRY_SLOT_POOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus)
#include <stdatomic.h>
#endif

#include "nalloc/internal/base.h"
#include "nalloc/internal/id.h"
#include "nalloc/internal/owner_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_REGISTRY_SLOT_POOL_WORDS UINT8_C(64)
#define NALLOC_REGISTRY_SLOT_POOL_BYTES ((size_t)UINT16_C(576))

typedef uint8_t nalloc_registry_slot_pool_result;

#define NALLOC_REGISTRY_SLOT_POOL_ACQUIRED UINT8_C(0)
#define NALLOC_REGISTRY_SLOT_POOL_UNAVAILABLE UINT8_C(1)
#define NALLOC_REGISTRY_SLOT_POOL_INVALID UINT8_C(2)

#if defined(__cplusplus)
typedef struct nalloc_registry_slot_pool nalloc_registry_slot_pool;
#else
typedef _Atomic uint64_t nalloc_registry_slot_pool_atomic_word;

typedef struct nalloc_registry_slot_pool {
  NALLOC_ALIGNAS(64)
  nalloc_registry_slot_pool_atomic_word
      available_words[NALLOC_REGISTRY_SLOT_POOL_WORDS];
  uint16_t first_slot;
  uint16_t slot_count;
  uint8_t padding[60];
} nalloc_registry_slot_pool;

_Static_assert(sizeof(nalloc_registry_slot_pool) ==
                   NALLOC_REGISTRY_SLOT_POOL_BYTES,
               "registry slot pool has a fixed production footprint");
_Static_assert(_Alignof(nalloc_registry_slot_pool) == NALLOC_CACHE_LINE_BYTES,
               "registry slot leaves begin on a cache line");
_Static_assert(sizeof(nalloc_registry_slot_pool_atomic_word) ==
                   sizeof(uint64_t),
               "registry slot leaves remain compact");
#endif

/* Initialization is single-threaded over one immutable contiguous global slot
 * range. Every represented slot initially becomes available. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_registry_slot_pool_initialize(nalloc_registry_slot_pool *pool,
                                     uint16_t first_slot, uint16_t slot_count);

/* Begins at one local slot and visits each leaf word at most twice. Each
 * candidate word gets one acquire CAS; interference is skipped, never polled.
 */
NALLOC_NOINLINE NALLOC_COLD nalloc_registry_slot_pool_result
nalloc_registry_slot_pool_try_acquire(nalloc_registry_slot_pool *pool,
                                      uint16_t start_local,
                                      nalloc_slot_id *slot);

/* Release-publishes completed registry close before the slot becomes
 * selectable. Duplicate or out-of-range releases are rejected. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_registry_slot_pool_release_checked(nalloc_registry_slot_pool *pool,
                                          nalloc_slot_id slot);

bool nalloc_registry_slot_pool_atomics_are_lock_free(
    const nalloc_registry_slot_pool *pool);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_registry_slot_pool_is_canonical(const nalloc_registry_slot_pool *pool);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
