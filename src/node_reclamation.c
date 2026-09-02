#include "nalloc/internal/node_reclamation.h"

static bool nalloc_node_reclamation_policy_is_canonical(
    const nalloc_node_reclamation_policy *policy) {
  return policy != NULL &&
         policy->retained_page_limit <= NALLOC_NODE_RETENTION_PAGE_CAPACITY &&
         policy->owner_policy.retained_page_limit == 0U &&
         nalloc_retention_policy_is_canonical(&policy->owner_policy) &&
         nalloc_extent_retention_policy_is_canonical(&policy->shared_policy);
}

static bool nalloc_node_reclamation_inputs_are_canonical(
    nalloc_node_maintenance *maintenance, nalloc_owner_registry_record *owners,
    uint16_t first_slot, uint16_t owner_count,
    const nalloc_node_reclamation_policy *policy,
    nalloc_owner_retention *owner_observations,
    nalloc_retention_policy *owner_policies,
    nalloc_node_reclamation_report *report) {
  return maintenance != NULL &&
         first_slot < NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX &&
         owner_count <=
             (uint16_t)(NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - first_slot) &&
         (owner_count == 0U || (owners != NULL && owner_observations != NULL &&
                                owner_policies != NULL)) &&
         nalloc_node_reclamation_policy_is_canonical(policy) && report != NULL;
}

static bool nalloc_node_reclamation_observed_pages(
    const nalloc_owner_retention *owners, uint32_t shared_pages,
    uint64_t *observed_pages, uint16_t owner_count) {
  uint64_t pages = shared_pages;
  for (uint16_t index = 0U; index < owner_count; ++index) {
    if (owners[index].retained_pages > NALLOC_RETENTION_OWNER_PAGE_CAPACITY ||
        pages > NALLOC_NODE_RETENTION_PAGE_CAPACITY -
                    owners[index].retained_pages) {
      return false;
    }
    pages += owners[index].retained_pages;
  }
  *observed_pages = pages;
  return true;
}

static nalloc_extent_retention_report
nalloc_node_reclamation_no_shared_work(void) {
  return (nalloc_extent_retention_report){
      .outcome = NALLOC_RETENTION_NO_WORK,
      .operation_status = NALLOC_VM_OK,
  };
}

static nalloc_node_maintenance_status
nalloc_node_reclamation_finish(nalloc_node_maintenance *maintenance,
                               uint32_t generation,
                               nalloc_node_reclamation_report *completed,
                               nalloc_node_reclamation_report *report,
                               nalloc_node_maintenance_status status) {
  const nalloc_node_maintenance_status completion =
      nalloc_node_maintenance_complete(maintenance, generation);
  if (completion != NALLOC_NODE_MAINTENANCE_READY) {
    return completion;
  }
  completed->generation = generation;
  completed->request_kind = NALLOC_NODE_MAINTENANCE_REQUEST_NONE;
  *report = *completed;
  return status;
}

static nalloc_node_maintenance_status nalloc_node_reclamation_publish_report(
    nalloc_node_maintenance *maintenance, uint64_t retained_page_limit,
    nalloc_node_reclamation_report *published,
    nalloc_node_reclamation_report *report) {
  uint32_t generation = 0U;
  const nalloc_node_maintenance_status status =
      nalloc_node_maintenance_publish_report_request(
          maintenance, retained_page_limit, &generation);
  if (status != NALLOC_NODE_MAINTENANCE_READY) {
    return status;
  }
  published->generation = generation;
  published->request_kind = NALLOC_NODE_MAINTENANCE_REQUEST_REPORT;
  *report = *published;
  return NALLOC_NODE_MAINTENANCE_READY;
}

static nalloc_node_maintenance_status nalloc_node_reclamation_consume_report(
    nalloc_node_maintenance *maintenance, nalloc_owner_registry_record *owners,
    uint16_t first_slot, uint16_t owner_count,
    const nalloc_page_slot_runtime *page_slots,
    const nalloc_node_maintenance_request *request,
    const nalloc_node_reclamation_policy *policy,
    nalloc_owner_retention *owner_observations,
    nalloc_retention_policy *owner_policies,
    nalloc_extent_retention_cursor *shared_cursor,
    nalloc_node_reclamation_report *report) {
  const nalloc_node_maintenance_status collected =
      nalloc_node_maintenance_collect_owner_reports(
          maintenance, owners, first_slot, owner_count, request->generation,
          owner_observations);
  if (collected != NALLOC_NODE_MAINTENANCE_READY) {
    return collected;
  }

  nalloc_extent_retention_observation shared_observation;
  if (!nalloc_extent_retention_observe(page_slots, &shared_observation)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  nalloc_node_reclamation_report scheduled = {
      .shared_reclamation = nalloc_node_reclamation_no_shared_work(),
      .generation = request->generation,
      .shared_retained_pages = shared_observation.retained_pages,
      .request_kind = request->kind,
  };
  if (!nalloc_node_reclamation_observed_pages(
          owner_observations, shared_observation.retained_pages,
          &scheduled.observed_retained_pages, owner_count)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (scheduled.observed_retained_pages <= request->retained_page_limit) {
    return nalloc_node_reclamation_finish(maintenance, request->generation,
                                          &scheduled, report,
                                          NALLOC_NODE_MAINTENANCE_READY);
  }
  if (request->generation == NALLOC_NODE_MAINTENANCE_GENERATION_MAX) {
    return nalloc_node_reclamation_finish(
        maintenance, request->generation, &scheduled, report,
        NALLOC_NODE_MAINTENANCE_GENERATION_EXHAUSTED);
  }

  const nalloc_shared_retention shared = {
      .retained_pages = shared_observation.retained_pages,
      .protected_pages = shared_observation.protected_pages,
      .eligible = UINT8_C(1),
      .reserved = {0U, 0U, 0U},
  };
  if (!nalloc_node_retention_plan(owner_observations, owner_count, &shared,
                                  request->retained_page_limit,
                                  &policy->owner_policy, owner_policies,
                                  &scheduled.shared_retained_page_limit,
                                  &scheduled.budget_shortfall_pages)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }

  uint32_t reclaim_generation = 0U;
  const nalloc_node_maintenance_status published =
      nalloc_node_maintenance_publish_reclaim_request(
          maintenance, owners, owner_count, request->retained_page_limit,
          &policy->owner_policy, owner_policies,
          scheduled.shared_retained_page_limit, &reclaim_generation);
  if (published != NALLOC_NODE_MAINTENANCE_READY) {
    return published;
  }
  scheduled.generation = reclaim_generation;
  scheduled.request_kind = NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM;

  const uint32_t shared_excess =
      shared_observation.retained_pages > scheduled.shared_retained_page_limit
          ? shared_observation.retained_pages -
                scheduled.shared_retained_page_limit
          : 0U;
  if (shared_excess != 0U) {
    nalloc_extent_retention_policy shared_policy = policy->shared_policy;
    if (shared_policy.page_goal > shared_excess) {
      shared_policy.page_goal = shared_excess;
    }
    scheduled.shared_reclamation = nalloc_extent_retention_reclaim(
        page_slots, &shared_policy, shared_cursor);
  }
  *report = scheduled;
  return NALLOC_NODE_MAINTENANCE_READY;
}

nalloc_node_maintenance_status
nalloc_node_reclamation_step(nalloc_node_maintenance *maintenance,
                             nalloc_owner_registry_record *owners,
                             uint16_t first_slot, uint16_t owner_count,
                             const nalloc_page_slot_runtime *page_slots,
                             const nalloc_node_reclamation_policy *policy,
                             nalloc_owner_retention *owner_observations,
                             nalloc_retention_policy *owner_policies,
                             nalloc_extent_retention_cursor *shared_cursor,
                             nalloc_node_reclamation_report *report) {
  if (!nalloc_node_reclamation_inputs_are_canonical(
          maintenance, owners, first_slot, owner_count, policy,
          owner_observations, owner_policies, report)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }

  nalloc_node_maintenance_request request;
  const nalloc_node_maintenance_status read =
      nalloc_node_maintenance_request_read(maintenance, &request);
  if (read != NALLOC_NODE_MAINTENANCE_READY) {
    return read;
  }
  nalloc_node_reclamation_report transitioned = {
      .shared_reclamation = nalloc_node_reclamation_no_shared_work(),
  };
  if (request.kind == NALLOC_NODE_MAINTENANCE_REQUEST_NONE) {
    return nalloc_node_reclamation_publish_report(
        maintenance, policy->retained_page_limit, &transitioned, report);
  }
  if (request.kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT) {
    if (!nalloc_extent_retention_cursor_is_canonical(page_slots,
                                                     shared_cursor)) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
    return nalloc_node_reclamation_consume_report(
        maintenance, owners, first_slot, owner_count, page_slots, &request,
        policy, owner_observations, owner_policies, shared_cursor, report);
  }

  const nalloc_node_maintenance_status collected =
      nalloc_node_maintenance_collect_owner_reports(
          maintenance, owners, first_slot, owner_count, request.generation,
          owner_observations);
  if (collected != NALLOC_NODE_MAINTENANCE_READY) {
    return collected;
  }
  if (request.generation == NALLOC_NODE_MAINTENANCE_GENERATION_MAX) {
    return nalloc_node_reclamation_finish(
        maintenance, request.generation, &transitioned, report,
        NALLOC_NODE_MAINTENANCE_GENERATION_EXHAUSTED);
  }
  return nalloc_node_reclamation_publish_report(
      maintenance, policy->retained_page_limit, &transitioned, report);
}
