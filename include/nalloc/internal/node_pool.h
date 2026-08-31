#ifndef NALLOC_INTERNAL_NODE_POOL_H
#define NALLOC_INTERNAL_NODE_POOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/abandoned_set.h"
#include "nalloc/internal/base.h"
#include "nalloc/internal/chunk_claim.h"
#include "nalloc/internal/chunk_claim_directory.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/node_maintenance.h"
#include "nalloc/internal/owner_registry.h"
#include "nalloc/internal/registry_slot_pool.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_NODE_POOL_DIRECTORY_OFFSET ((size_t)0U)
#define NALLOC_NODE_POOL_ABANDONED_OFFSET                                      \
  (NALLOC_NODE_POOL_DIRECTORY_OFFSET + NALLOC_CHUNK_CLAIM_DIRECTORY_BYTES)
#define NALLOC_NODE_POOL_SLOT_POOL_OFFSET                                      \
  (NALLOC_NODE_POOL_ABANDONED_OFFSET + NALLOC_ABANDONED_SET_RECORD_BYTES)
#define NALLOC_NODE_POOL_MAINTENANCE_OFFSET                                    \
  (NALLOC_NODE_POOL_SLOT_POOL_OFFSET + NALLOC_REGISTRY_SLOT_POOL_BYTES)
#define NALLOC_NODE_POOL_GROUPS_OFFSET                                         \
  (NALLOC_NODE_POOL_MAINTENANCE_OFFSET + NALLOC_NODE_MAINTENANCE_BYTES)
#define NALLOC_NODE_POOL_HANDLE_BYTES ((size_t)UINT8_C(64))

typedef uint8_t nalloc_node_pool_state;

#define NALLOC_NODE_POOL_EMPTY UINT8_C(0)
#define NALLOC_NODE_POOL_READY UINT8_C(1)
#define NALLOC_NODE_POOL_CLEANUP UINT8_C(2)

typedef uint8_t nalloc_node_pool_outcome;

#define NALLOC_NODE_POOL_BOOTSTRAP_READY UINT8_C(0)
#define NALLOC_NODE_POOL_BOOTSTRAP_RETRYABLE UINT8_C(1)
#define NALLOC_NODE_POOL_BOOTSTRAP_QUARANTINED UINT8_C(2)
#define NALLOC_NODE_POOL_BOOTSTRAP_FAILED UINT8_C(3)
#define NALLOC_NODE_POOL_BOOTSTRAP_CLEANUP_REQUIRED UINT8_C(4)
#define NALLOC_NODE_POOL_BOOTSTRAP_INVALID UINT8_C(5)

typedef struct {
  nalloc_node_pool_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_node_pool_result;

typedef struct {
  uint32_t first_group;
  uint32_t group_count;
  uint16_t first_slot;
  uint16_t slot_count;
} nalloc_node_pool_config;

typedef struct {
  NALLOC_ALIGNAS(64) nalloc_vm_region reservation;
  size_t usable_bytes;
  size_t page_size;
  size_t leading_guard_bytes;
  uint32_t first_group;
  uint32_t group_count;
  uint16_t first_slot;
  uint16_t slot_count;
  nalloc_node_pool_state state;
  uint8_t padding[11];
} nalloc_node_pool;

typedef struct {
  nalloc_chunk_claim_directory *claim_directory;
  nalloc_abandoned_set *abandoned;
  nalloc_registry_slot_pool *slot_pool;
  nalloc_node_maintenance *maintenance;
  nalloc_chunk_claim_group *claim_groups;
  nalloc_owner_registry_record *registry_records;
  uint32_t group_count;
  uint16_t first_slot;
  uint16_t slot_count;
} nalloc_node_pool_components;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_node_pool) == NALLOC_NODE_POOL_HANDLE_BYTES);
static_assert(alignof(nalloc_node_pool) == NALLOC_CACHE_LINE_BYTES);
static_assert(NALLOC_NODE_POOL_GROUPS_OFFSET % NALLOC_CACHE_LINE_BYTES == 0U);
static_assert(sizeof(nalloc_node_pool_result) == 2U);
#else
_Static_assert(sizeof(nalloc_node_pool) == NALLOC_NODE_POOL_HANDLE_BYTES,
               "node-pool handle remains one cache line");
_Static_assert(_Alignof(nalloc_node_pool) == NALLOC_CACHE_LINE_BYTES,
               "node-pool handle remains cache-line aligned");
_Static_assert(NALLOC_NODE_POOL_GROUPS_OFFSET % NALLOC_CACHE_LINE_BYTES == 0U,
               "node-pool claim groups begin on a cache line");
_Static_assert(sizeof(nalloc_node_pool_result) == 2U,
               "node-pool bootstrap results remain compact");
#endif

bool nalloc_node_pool_has_reservation(const nalloc_node_pool *pool);
bool nalloc_node_pool_is_ready(const nalloc_node_pool *pool);

/* Reports the committed interior and complete guarded reservation sizes. */
bool nalloc_node_pool_try_sizes(size_t page_size, size_t leading_guard_bytes,
                                uint32_t group_count, size_t *usable_bytes,
                                size_t *reservation_bytes);

/* Bootstrap is single-owner cold work. The supplied backend context owns NUMA
 * placement policy. The node is READY only after every registry page covering
 * its immutable slot range is committed and initialized. */
NALLOC_NOINLINE NALLOC_COLD nalloc_node_pool_result nalloc_node_pool_bootstrap(
    const nalloc_vm_backend *backend, const nalloc_geometry_layout *layout,
    nalloc_node_pool_config config, nalloc_node_pool *pool);

/* Release requires external quiescence. Once called, the node becomes
 * cleanup-only; a failed OS release preserves the exact reservation handle. */
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status nalloc_node_pool_release(
    const nalloc_vm_backend *backend, nalloc_node_pool *pool);

/* Resolves only separately mapped allocator metadata. The caller publishes a
 * READY handle to other threads with an external release/acquire edge. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_node_pool_resolve(const nalloc_node_pool *pool,
                         const nalloc_geometry_layout *layout,
                         nalloc_node_pool_components *components);

/* Complete inspection requires external quiescence. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_node_pool_is_canonical(const nalloc_node_pool *pool,
                              const nalloc_geometry_layout *layout);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
