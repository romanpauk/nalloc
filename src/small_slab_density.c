#include "nalloc/internal/small_slab_density.h"

bool nalloc_small_slab_density_policy_is_canonical(
    const nalloc_small_slab_density_policy *policy, uint16_t slot_count) {
  return policy != NULL && slot_count != 0U && policy->dense_min_live != 0U &&
         policy->dense_min_live <= slot_count && policy->reserved == 0U;
}

nalloc_small_slab_density_category nalloc_small_slab_density_try_classify(
    const nalloc_small_slab_density_policy *policy, uint16_t slot_count,
    uint16_t available) {
  if (!nalloc_small_slab_density_policy_is_canonical(policy, slot_count) ||
      available > slot_count) {
    return NALLOC_SMALL_SLAB_DENSITY_INVALID;
  }
  return nalloc_small_slab_density_classify(policy, slot_count, available);
}
