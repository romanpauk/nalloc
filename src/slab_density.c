#include "nalloc/internal/slab_density.h"

bool nalloc_slab_density_policy_is_canonical(
    const nalloc_slab_density_policy *policy, uint16_t slot_count) {
  return policy != NULL && slot_count != 0U && policy->dense_min_live != 0U &&
         policy->dense_min_live <= slot_count && policy->reserved == 0U;
}

nalloc_slab_density_category
nalloc_slab_density_classify(const nalloc_slab_density_policy *policy,
                             uint16_t slot_count, uint16_t available) {
  if (!nalloc_slab_density_policy_is_canonical(policy, slot_count) ||
      available > slot_count) {
    return NALLOC_SLAB_DENSITY_INVALID;
  }
  if (available == 0U) {
    return NALLOC_SLAB_DENSITY_FULL;
  }
  const uint16_t live = (uint16_t)(slot_count - available);
  if (live == 0U) {
    return NALLOC_SLAB_DENSITY_EMPTY;
  }
  return live >= policy->dense_min_live ? NALLOC_SLAB_DENSITY_DENSE
                                        : NALLOC_SLAB_DENSITY_SPARSE;
}
