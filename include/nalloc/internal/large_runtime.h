#ifndef NALLOC_INTERNAL_LARGE_RUNTIME_H
#define NALLOC_INTERNAL_LARGE_RUNTIME_H

#include "nalloc/internal/large_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_LARGE_RUNTIME_BYTES (sizeof(void *) * (size_t)UINT8_C(3))

typedef uint8_t nalloc_large_outcome;

#define NALLOC_LARGE_OK UINT8_C(0)
#define NALLOC_LARGE_UNSUPPORTED_SIZE UINT8_C(1)
#define NALLOC_LARGE_UNAVAILABLE UINT8_C(2)
#define NALLOC_LARGE_RETRYABLE UINT8_C(3)
#define NALLOC_LARGE_QUARANTINED UINT8_C(4)
#define NALLOC_LARGE_FAILED UINT8_C(5)
#define NALLOC_LARGE_INVALID UINT8_C(6)

typedef struct {
  nalloc_large_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_large_result;

/* Read-only after publication. Group/extent cursors and the metadata claimant
 * token remain caller-owned policy. */
typedef struct {
  const nalloc_geometry_layout *layout;
  nalloc_large_pool *pool;
  const nalloc_vm_backend *backend;
} nalloc_large_runtime;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_large_result) == 2U);
static_assert(sizeof(nalloc_large_runtime) == NALLOC_LARGE_RUNTIME_BYTES);
#else
_Static_assert(sizeof(nalloc_large_result) == 2U,
               "large results remain two bytes");
_Static_assert(sizeof(nalloc_large_runtime) == NALLOC_LARGE_RUNTIME_BYTES,
               "large runtime contains only three pointers");
#endif

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_runtime_is_canonical(const nalloc_large_runtime *runtime);

/* Maps size/alignment to a generated zone, claims one complete extent, and
 * publishes only after metadata and requested payload pages are accessible.
 * Output remains unchanged on failure. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_result nalloc_large_allocate(
    const nalloc_large_runtime *runtime, nalloc_owner_token claimant,
    nalloc_large_group_id start_group, nalloc_extent_id start_extent,
    size_t size, size_t alignment, uintptr_t *address);

/* Accepts only an exact live allocation base. Logical free retains the
 * committed prefix and performs no payload access or VM operation. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_result
nalloc_large_deallocate(const nalloc_large_runtime *runtime, uintptr_t address);

/* Exact live allocation-base lookup through descriptor/head metadata.
 * Requires lifecycle synchronization with deallocation. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_usable_size(const nalloc_large_runtime *runtime, uintptr_t address,
                         size_t *usable_size);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
