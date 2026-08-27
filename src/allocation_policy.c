#include "nalloc/internal/allocation_policy.h"

const nalloc_allocation_policy_record
    nalloc_allocation_policy_records[NALLOC_ALLOCATION_POLICY_COUNT] = {
#include "nalloc/internal/generated/allocation_policy_data.inc"
};

_Static_assert(sizeof(nalloc_allocation_policy_records) ==
                   (size_t)NALLOC_ALLOCATION_POLICY_COUNT *
                       NALLOC_ALLOCATION_POLICY_RECORD_BYTES,
               "generated allocation-policy table size must remain exact");

const nalloc_allocation_policy_record *
nalloc_allocation_policy_record_checked(nalloc_allocation_policy_id policy) {
  return policy < NALLOC_ALLOCATION_POLICY_COUNT
             ? nalloc_allocation_policy_record_for(policy)
             : NULL;
}

bool nalloc_allocation_policy_record_is_canonical(
    const nalloc_allocation_policy_record *policy) {
  return policy != NULL && policy->medium_max_pages != 0U &&
         policy->medium_max_pages <= NALLOC_CHUNK_PAGES &&
         nalloc_allocation_policy_medium_limit(policy) >
             NALLOC_SIZE_CLASS_SMALL_LIMIT;
}

nalloc_allocation_route nalloc_allocation_policy_route_checked(
    const nalloc_allocation_policy_record *policy, size_t page_size,
    size_t size, size_t alignment) {
  if (!nalloc_allocation_policy_record_is_canonical(policy) ||
      page_size != NALLOC_ALLOCATION_POLICY_PAGE_BYTES || size == 0U ||
      size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      !nalloc_size_is_power_of_two(alignment) ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return (nalloc_allocation_route){0U, nalloc_class_id_invalid(),
                                     NALLOC_ALLOCATION_INVALID, 0U};
  }
  return nalloc_allocation_policy_route_unchecked(policy, size, alignment);
}
