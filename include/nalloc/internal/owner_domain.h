#ifndef NALLOC_INTERNAL_OWNER_DOMAIN_H
#define NALLOC_INTERNAL_OWNER_DOMAIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/node_pool.h"
#include "nalloc/internal/page_arena.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_OWNER_DOMAIN_BYTES NALLOC_PAGE_ARENA_BYTES

typedef uint8_t nalloc_owner_domain_result;

#define NALLOC_OWNER_DOMAIN_OK UINT8_C(0)
#define NALLOC_OWNER_DOMAIN_UNAVAILABLE UINT8_C(1)
#define NALLOC_OWNER_DOMAIN_NOT_EMPTY UINT8_C(2)
#define NALLOC_OWNER_DOMAIN_PENDING UINT8_C(3)
#define NALLOC_OWNER_DOMAIN_RETRYABLE UINT8_C(4)
#define NALLOC_OWNER_DOMAIN_QUARANTINED UINT8_C(5)
#define NALLOC_OWNER_DOMAIN_INVALID UINT8_C(6)

/* Owner-local mutable state. It deliberately has ordinary alignment: callers
 * place different domains on separate owner threads, and universal cache-line
 * padding would expand this 80-byte handle to 128 bytes. */
typedef struct {
  nalloc_page_arena arena;
} nalloc_owner_domain;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_owner_domain) == NALLOC_OWNER_DOMAIN_BYTES);
static_assert(alignof(nalloc_owner_domain) == alignof(nalloc_page_arena));
#else
_Static_assert(sizeof(nalloc_owner_domain) == NALLOC_OWNER_DOMAIN_BYTES,
               "owner domain adds no state beyond its page arena");
_Static_assert(_Alignof(nalloc_owner_domain) == _Alignof(nalloc_page_arena),
               "owner domain retains ordinary owner-local alignment");
#endif

/* Initialization produces the unique all-zero inactive representation. It is
 * valid only for new storage or after the prior domain has been closed. */
bool nalloc_owner_domain_initialize(nalloc_owner_domain *domain);
bool nalloc_owner_domain_is_registered(const nalloc_owner_domain *domain);

/* Registration acquires one node-local slot and activates its already-ready
 * global registry record. A corrupt or exhausted claimed record is not made
 * available again. Output remains inactive unless the complete transaction
 * succeeds. */
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_domain_result
nalloc_owner_domain_register(const nalloc_node_pool *pool,
                             const nalloc_geometry_layout *layout,
                             uint16_t start_local, nalloc_owner_domain *domain);

/* The owner must first retire every chunk and reconcile every returned run.
 * Close never waits for a publisher: PENDING/RETRYABLE preserve the exact
 * domain for a later caller-driven attempt. */
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_domain_result
nalloc_owner_domain_close(const nalloc_node_pool *pool,
                          const nalloc_geometry_layout *layout,
                          nalloc_owner_domain *domain);

/* Complete inspection requires exclusive access to the owner-local domain.
 * Shared registry state is observed atomically. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_owner_domain_is_canonical(const nalloc_owner_domain *domain,
                                 const nalloc_node_pool *pool,
                                 const nalloc_geometry_layout *layout);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
