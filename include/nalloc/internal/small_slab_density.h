#ifndef NALLOC_INTERNAL_SMALL_SLAB_DENSITY_H
#define NALLOC_INTERNAL_SMALL_SLAB_DENSITY_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_small_slab_density_category;

#define NALLOC_SMALL_SLAB_DENSITY_FULL UINT8_C(0)
#define NALLOC_SMALL_SLAB_DENSITY_DENSE UINT8_C(1)
#define NALLOC_SMALL_SLAB_DENSITY_SPARSE UINT8_C(2)
#define NALLOC_SMALL_SLAB_DENSITY_EMPTY UINT8_C(3)
#define NALLOC_SMALL_SLAB_DENSITY_INVALID UINT8_MAX

typedef struct {
  uint16_t dense_min_live;
  bool allow_sparse_fallback;
  uint8_t reserved;
} nalloc_small_slab_density_policy;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_small_slab_density_policy) == 4U);
#else
_Static_assert(sizeof(nalloc_small_slab_density_policy) == 4U,
               "density policy remains a compact read-only value");
#endif

NALLOC_NOINLINE NALLOC_COLD bool nalloc_small_slab_density_policy_is_canonical(
    const nalloc_small_slab_density_policy *policy, uint16_t slot_count);

/* The caller has already established a canonical policy and an availability
 * no greater than slot_count. Refill scans use this compact arithmetic without
 * paying one cold function call per candidate. */
static inline nalloc_small_slab_density_category
nalloc_small_slab_density_classify(
    const nalloc_small_slab_density_policy *policy, uint16_t slot_count,
    uint16_t available) {
  if (available == 0U) {
    return NALLOC_SMALL_SLAB_DENSITY_FULL;
  }
  const uint16_t live = (uint16_t)(slot_count - available);
  if (live == 0U) {
    return NALLOC_SMALL_SLAB_DENSITY_EMPTY;
  }
  return live >= policy->dense_min_live ? NALLOC_SMALL_SLAB_DENSITY_DENSE
                                        : NALLOC_SMALL_SLAB_DENSITY_SPARSE;
}

NALLOC_NOINLINE NALLOC_COLD nalloc_small_slab_density_category
nalloc_small_slab_density_try_classify(
    const nalloc_small_slab_density_policy *policy, uint16_t slot_count,
    uint16_t available);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
