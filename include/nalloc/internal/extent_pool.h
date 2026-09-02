#ifndef NALLOC_INTERNAL_EXTENT_POOL_H
#define NALLOC_INTERNAL_EXTENT_POOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/extent_class.h"
#include "nalloc/internal/extent_partition.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_EXTENT_POOL_DIRECTORY_OFFSET ((size_t)0U)
#define NALLOC_EXTENT_POOL_DIRECTORY_PAGE_BYTES ((size_t)UINT32_C(4096))
#define NALLOC_EXTENT_POOL_GROUPS_OFFSET NALLOC_EXTENT_POOL_DIRECTORY_PAGE_BYTES
#define NALLOC_EXTENT_POOL_DIRECTORY_BYTES ((size_t)UINT32_C(128))
#define NALLOC_EXTENT_POOL_HANDLE_BYTES ((size_t)UINT32_C(64))
#define NALLOC_EXTENT_POOL_GROUP_COUNT_MAX UINT16_C(1510)
#define NALLOC_EXTENT_POOL_CLASS_GROUP_COUNT_MAX UINT16_C(164)

typedef uint8_t nalloc_extent_pool_state;

#define NALLOC_EXTENT_POOL_EMPTY UINT8_C(0)
#define NALLOC_EXTENT_POOL_PUBLISHED UINT8_C(1)
#define NALLOC_EXTENT_POOL_CLEANUP UINT8_C(2)

typedef uint8_t nalloc_extent_pool_outcome;

#define NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED UINT8_C(0)
#define NALLOC_EXTENT_POOL_BOOTSTRAP_FAILED UINT8_C(1)
#define NALLOC_EXTENT_POOL_BOOTSTRAP_CLEANUP_REQUIRED UINT8_C(2)
#define NALLOC_EXTENT_POOL_BOOTSTRAP_INVALID UINT8_C(3)

typedef struct {
  nalloc_extent_pool_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_extent_pool_status;

typedef struct {
  uint16_t first_group;
  uint16_t group_count;
} nalloc_extent_pool_class_record;

typedef struct {
  nalloc_extent_pool_class_record extent_classes[NALLOC_EXTENT_CLASS_COUNT];
  uint16_t group_count;
  nalloc_geometry_profile profile;
  uint8_t reserved;
  uint8_t padding[24];
} nalloc_extent_pool_directory;

typedef struct {
  NALLOC_ALIGNAS(64) nalloc_vm_region reservation;
  size_t usable_bytes;
  size_t page_size;
  size_t leading_guard_bytes;
  uint16_t group_count;
  nalloc_geometry_profile profile;
  nalloc_extent_pool_state state;
  uint8_t padding[20];
} nalloc_extent_pool;

typedef struct {
  const nalloc_extent_pool_directory *directory;
  nalloc_extent_class_group *groups;
  uint16_t group_count;
  uint16_t reserved;
} nalloc_extent_pool_components;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_extent_pool_status) == 2U);
static_assert(sizeof(nalloc_extent_pool_class_record) == 4U);
static_assert(sizeof(nalloc_extent_pool_directory) ==
              NALLOC_EXTENT_POOL_DIRECTORY_BYTES);
static_assert(sizeof(nalloc_extent_pool) == NALLOC_EXTENT_POOL_HANDLE_BYTES);
static_assert(alignof(nalloc_extent_pool) == NALLOC_CACHE_LINE_BYTES);
static_assert(NALLOC_EXTENT_POOL_GROUPS_OFFSET % NALLOC_EXTENT_PAGE_BYTES ==
              0U);
static_assert(NALLOC_EXTENT_POOL_GROUPS_OFFSET % NALLOC_CACHE_LINE_BYTES == 0U);
#else
_Static_assert(sizeof(nalloc_extent_pool_status) == 2U,
               "extent-pool status must remain compact");
_Static_assert(sizeof(nalloc_extent_pool_class_record) == 4U,
               "extent-pool class records must remain compact");
_Static_assert(sizeof(nalloc_extent_pool_directory) ==
                   NALLOC_EXTENT_POOL_DIRECTORY_BYTES,
               "extent-pool directory must remain two cache lines");
_Static_assert(sizeof(nalloc_extent_pool) == NALLOC_EXTENT_POOL_HANDLE_BYTES,
               "extent-pool handle must remain one cache line");
_Static_assert(_Alignof(nalloc_extent_pool) == NALLOC_CACHE_LINE_BYTES,
               "extent-pool handle must remain cache-line aligned");
_Static_assert(NALLOC_EXTENT_POOL_GROUPS_OFFSET % NALLOC_EXTENT_PAGE_BYTES ==
                   0U,
               "extent-pool groups must follow a complete directory page");
_Static_assert(NALLOC_EXTENT_POOL_GROUPS_OFFSET % NALLOC_CACHE_LINE_BYTES == 0U,
               "extent-pool groups must begin on a cache line");
#endif

bool nalloc_extent_pool_has_reservation(const nalloc_extent_pool *pool);
bool nalloc_extent_pool_is_published(const nalloc_extent_pool *pool);
bool nalloc_extent_pool_try_sizes(size_t page_size, size_t leading_guard_bytes,
                                  nalloc_geometry_profile profile,
                                  uint16_t *group_count, size_t *usable_bytes,
                                  size_t *reservation_bytes);

/* Bootstrap is exclusive cold work. It commits and initializes only separate
 * allocator metadata, then publishes the pool to its caller. */
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_pool_status
nalloc_extent_pool_bootstrap(const nalloc_vm_backend *backend,
                             const nalloc_geometry_layout *layout,
                             nalloc_extent_pool *pool);

/* Release requires external quiescence. Failure preserves an exact
 * cleanup-only reservation handle. */
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status nalloc_extent_pool_release(
    const nalloc_vm_backend *backend, nalloc_extent_pool *pool);

/* The caller release-publishes the handle before concurrent use. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_pool_resolve(const nalloc_extent_pool *pool,
                           nalloc_extent_pool_components *components);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_pool_group_resolve(
    const nalloc_extent_pool *pool, nalloc_extent_class_id extent_class,
    nalloc_extent_group_id group, nalloc_extent_class_group **resolved);

/* Scans at most the generated number of groups for one extent class. A
 * successful acquire claim owns the complete extent. Failed contenders imply
 * progress; no operation waits for another thread. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_pool_try_claim(
    nalloc_extent_pool *pool, nalloc_extent_class_id extent_class,
    nalloc_extent_group_id start_group, nalloc_extent_id start_extent,
    nalloc_extent_group_id *claimed_group, nalloc_extent_id *claimed_extent,
    nalloc_page_id *anchor_page);

/* O(1) exact counterpart to the bounded scan above. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_pool_try_claim_extent(
    nalloc_extent_pool *pool, nalloc_extent_class_id extent_class,
    nalloc_extent_group_id group, nalloc_extent_id extent,
    nalloc_page_id *anchor_page);

/* Descriptor/head retirement must happen before this release publication. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_pool_try_release_extent(
    nalloc_extent_pool *pool, nalloc_extent_class_id extent_class,
    nalloc_extent_group_id group, nalloc_page_id anchor_page);

bool nalloc_extent_pool_atomics_are_lock_free(const nalloc_extent_pool *pool);
/* Complete canonical inspection requires external quiescence. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_pool_is_canonical(const nalloc_extent_pool *pool);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
