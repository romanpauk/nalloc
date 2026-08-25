#ifndef NALLOC_INTERNAL_SLAB_DENSITY_H
#define NALLOC_INTERNAL_SLAB_DENSITY_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_slab_density_category;

#define NALLOC_SLAB_DENSITY_FULL UINT8_C(0)
#define NALLOC_SLAB_DENSITY_DENSE UINT8_C(1)
#define NALLOC_SLAB_DENSITY_SPARSE UINT8_C(2)
#define NALLOC_SLAB_DENSITY_EMPTY UINT8_C(3)
#define NALLOC_SLAB_DENSITY_INVALID UINT8_MAX

typedef struct {
  uint16_t dense_min_live;
  bool allow_sparse_fallback;
  uint8_t reserved;
} nalloc_slab_density_policy;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_slab_density_policy) == 4U);
#else
_Static_assert(sizeof(nalloc_slab_density_policy) == 4U,
               "density policy remains a compact read-only value");
#endif

NALLOC_NOINLINE NALLOC_COLD bool nalloc_slab_density_policy_is_canonical(
    const nalloc_slab_density_policy *policy, uint16_t slot_count);
NALLOC_NOINLINE NALLOC_COLD nalloc_slab_density_category
nalloc_slab_density_classify(const nalloc_slab_density_policy *policy,
                             uint16_t slot_count, uint16_t available);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
