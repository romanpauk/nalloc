#ifndef NALLOC_INTERNAL_VM_H
#define NALLOC_INTERNAL_VM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_vm_status;

#define NALLOC_VM_OK UINT8_C(0)
#define NALLOC_VM_INVALID_ARGUMENT UINT8_C(1)
#define NALLOC_VM_UNSUPPORTED UINT8_C(2)
#define NALLOC_VM_OUT_OF_MEMORY UINT8_C(3)
#define NALLOC_VM_SYSTEM_ERROR UINT8_C(4)

typedef uint8_t nalloc_vm_access;

#define NALLOC_VM_ACCESS_NONE UINT8_C(0)
#define NALLOC_VM_ACCESS_READ UINT8_C(1)
#define NALLOC_VM_ACCESS_READ_WRITE UINT8_C(2)

#define NALLOC_VM_CAP_LAZY_DISCARD (UINT32_C(1) << 0U)
#define NALLOC_VM_CAP_HUGE_PAGE_QUERY (UINT32_C(1) << 1U)

typedef struct {
  size_t page_size;
  size_t allocation_granularity;
  size_t huge_page_size;
  uint32_t capabilities;
} nalloc_vm_info;

typedef struct {
  uintptr_t base;
  size_t bytes;
} nalloc_vm_region;

/*
 * Backend contract:
 * - successful reserve returns an aligned, inaccessible exact reservation;
 * - commit/decommit/discard/protect ranges are native-page aligned and lie
 *   wholly inside a live reservation;
 * - decommit makes a range inaccessible and recommit observes fresh zeroes;
 * - discard leaves a range accessible, with contents allowed to survive;
 * - failed query/reserve/release calls leave caller-owned outputs unchanged.
 *
 * VM policy and region ownership remain above this interface. Implementations
 * must not allocate through the C/C++ allocation API.
 */

typedef nalloc_vm_status (*nalloc_vm_query_fn)(void *context,
                                               nalloc_vm_info *info);
typedef nalloc_vm_status (*nalloc_vm_reserve_fn)(void *context, size_t bytes,
                                                 size_t alignment,
                                                 nalloc_vm_region *region);
typedef nalloc_vm_status (*nalloc_vm_range_fn)(void *context, uintptr_t address,
                                               size_t bytes);
typedef nalloc_vm_status (*nalloc_vm_protect_fn)(void *context,
                                                 uintptr_t address,
                                                 size_t bytes,
                                                 nalloc_vm_access access);
typedef nalloc_vm_status (*nalloc_vm_release_fn)(void *context,
                                                 nalloc_vm_region region);

typedef struct {
  void *context;
  nalloc_vm_query_fn query;
  nalloc_vm_reserve_fn reserve;
  nalloc_vm_range_fn commit;
  nalloc_vm_range_fn decommit;
  nalloc_vm_range_fn discard;
  nalloc_vm_protect_fn protect;
  nalloc_vm_release_fn release;
} nalloc_vm_backend;

bool nalloc_vm_backend_is_complete(const nalloc_vm_backend *backend);

NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_vm_query(const nalloc_vm_backend *backend, nalloc_vm_info *info);
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_vm_reserve(const nalloc_vm_backend *backend, size_t bytes,
                  size_t alignment, nalloc_vm_region *region);
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status nalloc_vm_commit(
    const nalloc_vm_backend *backend, uintptr_t address, size_t bytes);
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status nalloc_vm_decommit(
    const nalloc_vm_backend *backend, uintptr_t address, size_t bytes);
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status nalloc_vm_discard(
    const nalloc_vm_backend *backend, uintptr_t address, size_t bytes);
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_vm_protect(const nalloc_vm_backend *backend, uintptr_t address,
                  size_t bytes, nalloc_vm_access access);
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_vm_release(const nalloc_vm_backend *backend, nalloc_vm_region *region);

/* Process-wide stateless platform backend; operations are slow paths. */
const nalloc_vm_backend *nalloc_vm_platform_backend(void);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
