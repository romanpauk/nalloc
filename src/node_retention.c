#include "nalloc/internal/node_retention.h"

static bool nalloc_node_retention_try_add(uint64_t left, uint64_t right,
                                          uint64_t *sum) {
  if (sum == NULL || left > UINT64_MAX - right) {
    return false;
  }
  *sum = left + right;
  return true;
}

static bool nalloc_node_retention_try_multiply(uint64_t left, uint64_t right,
                                               uint64_t *product) {
  if (product == NULL || (left != 0U && right > UINT64_MAX / left)) {
    return false;
  }
  *product = left * right;
  return true;
}

static bool
nalloc_owner_retention_is_canonical(const nalloc_owner_retention *owner) {
  return owner->retained_pages <= NALLOC_RETENTION_OWNER_PAGE_CAPACITY &&
         owner->protected_pages <= owner->retained_pages &&
         owner->eligible <= UINT8_C(1) && owner->reserved[0] == 0U &&
         owner->reserved[1] == 0U && owner->reserved[2] == 0U;
}

static NALLOC_ALWAYS_INLINE bool
nalloc_shared_retention_is_canonical(const nalloc_shared_retention *shared) {
  return shared->retained_pages <= NALLOC_EXTENT_RETENTION_PAGE_CAPACITY &&
         shared->protected_pages <= shared->retained_pages &&
         shared->eligible <= UINT8_C(1) && shared->reserved[0] == 0U &&
         shared->reserved[1] == 0U && shared->reserved[2] == 0U;
}

bool nalloc_node_retention_plan(const nalloc_owner_retention *owners,
                                uint16_t owner_count,
                                const nalloc_shared_retention *shared,
                                uint64_t retained_page_limit,
                                const nalloc_retention_policy *policy,
                                nalloc_retention_policy *owner_policies,
                                uint32_t *shared_retained_page_limit,
                                uint64_t *budget_shortfall_pages) {
  if (owner_count > NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      retained_page_limit > NALLOC_NODE_RETENTION_PAGE_CAPACITY ||
      policy == NULL || policy->retained_page_limit != 0U ||
      !nalloc_retention_policy_is_canonical(policy) || shared == NULL ||
      !nalloc_shared_retention_is_canonical(shared) ||
      shared_retained_page_limit == NULL || budget_shortfall_pages == NULL ||
      (owner_count != 0U && (owners == NULL || owner_policies == NULL))) {
    return false;
  }

  uint64_t ineligible_pages = 0U;
  uint64_t eligible_pages = 0U;
  uint64_t protected_pages = 0U;
  uint64_t surplus_pages = 0U;
  for (uint16_t index = 0U; index < owner_count; ++index) {
    const nalloc_owner_retention owner = owners[index];
    if (!nalloc_owner_retention_is_canonical(&owner)) {
      return false;
    }
    if (owner.eligible == 0U) {
      if (!nalloc_node_retention_try_add(ineligible_pages, owner.retained_pages,
                                         &ineligible_pages)) {
        return false;
      }
      continue;
    }
    if (!nalloc_node_retention_try_add(eligible_pages, owner.retained_pages,
                                       &eligible_pages) ||
        !nalloc_node_retention_try_add(protected_pages, owner.protected_pages,
                                       &protected_pages) ||
        !nalloc_node_retention_try_add(
            surplus_pages,
            (uint64_t)(owner.retained_pages - owner.protected_pages),
            &surplus_pages)) {
      return false;
    }
  }
  if (shared->eligible == 0U) {
    if (!nalloc_node_retention_try_add(ineligible_pages, shared->retained_pages,
                                       &ineligible_pages)) {
      return false;
    }
  } else if (!nalloc_node_retention_try_add(
                 eligible_pages, shared->retained_pages, &eligible_pages) ||
             !nalloc_node_retention_try_add(
                 protected_pages, shared->protected_pages, &protected_pages) ||
             !nalloc_node_retention_try_add(
                 surplus_pages,
                 (uint64_t)(shared->retained_pages - shared->protected_pages),
                 &surplus_pages)) {
    return false;
  }

  uint64_t minimum_pages = 0U;
  if (!nalloc_node_retention_try_add(ineligible_pages, protected_pages,
                                     &minimum_pages)) {
    return false;
  }
  const uint64_t eligible_limit = retained_page_limit > ineligible_pages
                                      ? retained_page_limit - ineligible_pages
                                      : 0U;
  const uint64_t apportioned_limit =
      eligible_pages < eligible_limit ? eligible_pages : eligible_limit;
  const uint64_t distributable_pages = protected_pages < apportioned_limit
                                           ? apportioned_limit - protected_pages
                                           : 0U;

  /* This checked ceiling proves every second-pass product safe before output
   * mutation begins: cumulative surplus never exceeds surplus_pages. */
  uint64_t product_ceiling = 0U;
  if (!nalloc_node_retention_try_multiply(distributable_pages, surplus_pages,
                                          &product_ceiling)) {
    return false;
  }
  (void)product_ceiling;

  uint64_t cumulative_surplus = 0U;
  uint64_t prior_share = 0U;
  for (uint16_t index = 0U; index < owner_count; ++index) {
    const nalloc_owner_retention owner = owners[index];
    uint64_t retained_target = owner.retained_pages;
    if (owner.eligible != 0U) {
      const uint64_t owner_surplus =
          (uint64_t)(owner.retained_pages - owner.protected_pages);
      cumulative_surplus += owner_surplus;
      const uint64_t cumulative_share =
          surplus_pages == 0U
              ? 0U
              : (distributable_pages * cumulative_surplus) / surplus_pages;
      retained_target =
          (uint64_t)owner.protected_pages + (cumulative_share - prior_share);
      prior_share = cumulative_share;
    }
    owner_policies[index] = *policy;
    owner_policies[index].retained_page_limit = (uint16_t)retained_target;
  }
  uint64_t shared_target = shared->retained_pages;
  if (shared->eligible != 0U) {
    shared_target =
        (uint64_t)shared->protected_pages + (distributable_pages - prior_share);
  }
  *shared_retained_page_limit = (uint32_t)shared_target;
  *budget_shortfall_pages = minimum_pages > retained_page_limit
                                ? minimum_pages - retained_page_limit
                                : 0U;
  return true;
}
