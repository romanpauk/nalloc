#include "nalloc/internal/node_maintenance.h"

#include <string.h>

#define NALLOC_NODE_MAINTENANCE_LIMIT_MASK UINT64_C(0x3fffffff)
#define NALLOC_NODE_MAINTENANCE_KIND_SHIFT UINT32_C(30)
#define NALLOC_NODE_MAINTENANCE_KIND_MASK UINT64_C(0x3)
#define NALLOC_NODE_MAINTENANCE_GENERATION_SHIFT UINT32_C(32)
#define NALLOC_NODE_MAINTENANCE_GENERATION_MASK UINT64_C(0x0fffffff)
#define NALLOC_NODE_MAINTENANCE_REQUEST_RESERVED_MASK                          \
  UINT64_C(0xf000000000000000)

#define NALLOC_NODE_MAINTENANCE_OWNER_LIMIT_MASK UINT64_C(0x1fff)
#define NALLOC_NODE_MAINTENANCE_OWNER_GENERATION_SHIFT UINT32_C(13)
#define NALLOC_NODE_MAINTENANCE_OWNER_GENERATION_MASK UINT64_C(0xfffff)
#define NALLOC_NODE_MAINTENANCE_OWNER_LIMIT_RESERVED_MASK                      \
  UINT64_C(0xfffffffe00000000)

#define NALLOC_NODE_MAINTENANCE_REPORT_RETAINED_MASK UINT64_C(0x1fff)
#define NALLOC_NODE_MAINTENANCE_REPORT_OUTCOME_SHIFT UINT32_C(13)
#define NALLOC_NODE_MAINTENANCE_REPORT_OUTCOME_MASK UINT64_C(0x7)
#define NALLOC_NODE_MAINTENANCE_REPORT_OWNER_SHIFT UINT32_C(16)
#define NALLOC_NODE_MAINTENANCE_REPORT_OWNER_MASK UINT64_C(0xfffff)
#define NALLOC_NODE_MAINTENANCE_REPORT_REQUEST_SHIFT UINT32_C(36)
#define NALLOC_NODE_MAINTENANCE_REPORT_REQUEST_MASK UINT64_C(0x0fffffff)

#define NALLOC_NODE_MAINTENANCE_POLICY_MAXIMUM_SHIFT UINT32_C(0)
#define NALLOC_NODE_MAINTENANCE_POLICY_MINIMUM_SHIFT UINT32_C(16)
#define NALLOC_NODE_MAINTENANCE_POLICY_RUNS_SHIFT UINT32_C(32)
#define NALLOC_NODE_MAINTENANCE_POLICY_RESERVED_MASK                           \
  UINT64_C(0xffffff0000000000)

_Static_assert(NALLOC_NODE_RETENTION_PAGE_CAPACITY <=
                   NALLOC_NODE_MAINTENANCE_LIMIT_MASK,
               "node retained-page ceiling fits its request word");
_Static_assert(NALLOC_RETENTION_OWNER_PAGE_CAPACITY <=
                   NALLOC_NODE_MAINTENANCE_OWNER_LIMIT_MASK,
               "owner retained-page ceiling fits its page-limit word");
_Static_assert(NALLOC_OWNER_REGISTRY_GENERATION_MAX <=
                   NALLOC_NODE_MAINTENANCE_OWNER_GENERATION_MASK,
               "owner-token generation fits maintenance words");
_Static_assert(NALLOC_NODE_MAINTENANCE_GENERATION_MAX <=
                   NALLOC_NODE_MAINTENANCE_REPORT_REQUEST_MASK,
               "request generation fits owner reports");
_Static_assert(NALLOC_RETENTION_INVALID <=
                   NALLOC_NODE_MAINTENANCE_REPORT_OUTCOME_MASK,
               "retention outcomes fit owner reports");

typedef struct {
  uint64_t retained_page_limit;
  uint32_t generation;
  nalloc_node_maintenance_request_kind kind;
} nalloc_node_maintenance_control;

typedef struct {
  uint32_t owner_generation;
  uint16_t retained_page_limit;
} nalloc_node_maintenance_owner_limit;

typedef struct {
  uint32_t request_generation;
  uint32_t owner_generation;
  uint16_t retained_pages;
  nalloc_retention_outcome outcome;
} nalloc_node_maintenance_packed_report;

static uint64_t
nalloc_node_maintenance_request_pack(nalloc_node_maintenance_request_kind kind,
                                     uint32_t generation,
                                     uint64_t retained_page_limit) {
  return (retained_page_limit & NALLOC_NODE_MAINTENANCE_LIMIT_MASK) |
         ((uint64_t)kind << NALLOC_NODE_MAINTENANCE_KIND_SHIFT) |
         ((uint64_t)generation << NALLOC_NODE_MAINTENANCE_GENERATION_SHIFT);
}

static bool nalloc_node_maintenance_request_unpack(
    uint64_t raw, nalloc_node_maintenance_control *control) {
  if (control == NULL ||
      (raw & NALLOC_NODE_MAINTENANCE_REQUEST_RESERVED_MASK) != 0U) {
    return false;
  }
  const nalloc_node_maintenance_control decoded = {
      .retained_page_limit = raw & NALLOC_NODE_MAINTENANCE_LIMIT_MASK,
      .generation =
          (uint32_t)((raw >> NALLOC_NODE_MAINTENANCE_GENERATION_SHIFT) &
                     NALLOC_NODE_MAINTENANCE_GENERATION_MASK),
      .kind =
          (nalloc_node_maintenance_request_kind)((raw >>
                                                  NALLOC_NODE_MAINTENANCE_KIND_SHIFT) &
                                                 NALLOC_NODE_MAINTENANCE_KIND_MASK),
  };
  if (decoded.kind > NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM ||
      decoded.generation > NALLOC_NODE_MAINTENANCE_GENERATION_MAX ||
      decoded.retained_page_limit > NALLOC_NODE_RETENTION_PAGE_CAPACITY ||
      (decoded.generation == 0U && raw != 0U) ||
      ((decoded.kind == NALLOC_NODE_MAINTENANCE_REQUEST_NONE ||
        decoded.kind == NALLOC_NODE_MAINTENANCE_REQUEST_PUBLISHING) &&
       decoded.retained_page_limit != 0U)) {
    return false;
  }
  *control = decoded;
  return true;
}

static uint64_t
nalloc_node_maintenance_policy_pack(const nalloc_retention_policy *policy) {
  return ((uint64_t)policy->maximum_pages_per_pass
          << NALLOC_NODE_MAINTENANCE_POLICY_MAXIMUM_SHIFT) |
         ((uint64_t)policy->minimum_run_pages
          << NALLOC_NODE_MAINTENANCE_POLICY_MINIMUM_SHIFT) |
         ((uint64_t)policy->maximum_runs_per_pass
          << NALLOC_NODE_MAINTENANCE_POLICY_RUNS_SHIFT);
}

static bool
nalloc_node_maintenance_policy_unpack(uint64_t raw,
                                      uint16_t retained_page_limit,
                                      nalloc_retention_policy *policy) {
  if (policy == NULL ||
      (raw & NALLOC_NODE_MAINTENANCE_POLICY_RESERVED_MASK) != 0U) {
    return false;
  }
  *policy = (nalloc_retention_policy){
      .retained_page_limit = retained_page_limit,
      .maximum_pages_per_pass = (uint16_t)raw,
      .minimum_run_pages = (uint16_t)(raw >> 16U),
      .maximum_runs_per_pass = (uint8_t)(raw >> 32U),
      .reserved = 0U,
  };
  return true;
}

static bool nalloc_node_maintenance_policy_matches(
    const nalloc_retention_policy *policy,
    const nalloc_retention_policy *owner_policy) {
  return nalloc_retention_policy_is_canonical(policy) &&
         policy->maximum_pages_per_pass ==
             owner_policy->maximum_pages_per_pass &&
         policy->minimum_run_pages == owner_policy->minimum_run_pages &&
         policy->maximum_runs_per_pass == owner_policy->maximum_runs_per_pass &&
         policy->reserved == 0U;
}

static uint64_t
nalloc_node_maintenance_owner_limit_pack(uint32_t owner_generation,
                                         uint16_t page_limit) {
  return (uint64_t)page_limit |
         ((uint64_t)owner_generation
          << NALLOC_NODE_MAINTENANCE_OWNER_GENERATION_SHIFT);
}

static bool nalloc_node_maintenance_owner_limit_unpack(
    uint64_t raw, nalloc_node_maintenance_owner_limit *owner_limit) {
  if (owner_limit == NULL ||
      (raw & NALLOC_NODE_MAINTENANCE_OWNER_LIMIT_RESERVED_MASK) != 0U) {
    return false;
  }
  const nalloc_node_maintenance_owner_limit decoded = {
      .owner_generation =
          (uint32_t)((raw >> NALLOC_NODE_MAINTENANCE_OWNER_GENERATION_SHIFT) &
                     NALLOC_NODE_MAINTENANCE_OWNER_GENERATION_MASK),
      .retained_page_limit =
          (uint16_t)(raw & NALLOC_NODE_MAINTENANCE_OWNER_LIMIT_MASK),
  };
  if (decoded.owner_generation == 0U ||
      decoded.owner_generation > NALLOC_OWNER_REGISTRY_GENERATION_MAX ||
      decoded.retained_page_limit > NALLOC_RETENTION_OWNER_PAGE_CAPACITY) {
    return false;
  }
  *owner_limit = decoded;
  return true;
}

static uint64_t nalloc_node_maintenance_report_pack(
    uint32_t request_generation, uint32_t owner_generation,
    uint16_t retained_pages, nalloc_retention_outcome outcome) {
  return (uint64_t)retained_pages |
         ((uint64_t)outcome << NALLOC_NODE_MAINTENANCE_REPORT_OUTCOME_SHIFT) |
         ((uint64_t)owner_generation
          << NALLOC_NODE_MAINTENANCE_REPORT_OWNER_SHIFT) |
         ((uint64_t)request_generation
          << NALLOC_NODE_MAINTENANCE_REPORT_REQUEST_SHIFT);
}

static bool nalloc_node_maintenance_report_unpack(
    uint64_t raw, nalloc_node_maintenance_packed_report *report) {
  if (report == NULL) {
    return false;
  }
  const nalloc_node_maintenance_packed_report decoded = {
      .request_generation =
          (uint32_t)((raw >> NALLOC_NODE_MAINTENANCE_REPORT_REQUEST_SHIFT) &
                     NALLOC_NODE_MAINTENANCE_REPORT_REQUEST_MASK),
      .owner_generation =
          (uint32_t)((raw >> NALLOC_NODE_MAINTENANCE_REPORT_OWNER_SHIFT) &
                     NALLOC_NODE_MAINTENANCE_REPORT_OWNER_MASK),
      .retained_pages =
          (uint16_t)(raw & NALLOC_NODE_MAINTENANCE_REPORT_RETAINED_MASK),
      .outcome =
          (nalloc_retention_outcome)((raw >>
                                      NALLOC_NODE_MAINTENANCE_REPORT_OUTCOME_SHIFT) &
                                     NALLOC_NODE_MAINTENANCE_REPORT_OUTCOME_MASK),
  };
  if (decoded.request_generation == 0U ||
      decoded.request_generation > NALLOC_NODE_MAINTENANCE_GENERATION_MAX ||
      decoded.owner_generation == 0U ||
      decoded.owner_generation > NALLOC_OWNER_REGISTRY_GENERATION_MAX ||
      decoded.retained_pages > NALLOC_RETENTION_OWNER_PAGE_CAPACITY ||
      decoded.outcome > NALLOC_RETENTION_INVALID) {
    return false;
  }
  *report = decoded;
  return true;
}

static bool
nalloc_node_maintenance_owner_matches(const nalloc_owner_registry_record *owner,
                                      nalloc_owner_token owner_token,
                                      bool require_active) {
  nalloc_owner_registry_snapshot snapshot;
  return nalloc_owner_registry_snapshot_read(owner, &snapshot) &&
         nalloc_owner_token_equal(snapshot.token, owner_token) &&
         (!require_active || snapshot.state == NALLOC_OWNER_REGISTRY_ACTIVE);
}

static bool nalloc_node_maintenance_request_is_canonical(
    const nalloc_node_maintenance_request *request) {
  if (request == NULL || request->generation == 0U ||
      request->generation > NALLOC_NODE_MAINTENANCE_GENERATION_MAX ||
      request->retained_page_limit > NALLOC_NODE_RETENTION_PAGE_CAPACITY) {
    return false;
  }
  for (size_t index = 0U; index < sizeof(request->reserved); ++index) {
    if (request->reserved[index] != 0U) {
      return false;
    }
  }
  if (request->kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT) {
    return request->owner_policy.retained_page_limit == 0U &&
           request->owner_policy.maximum_pages_per_pass == 0U &&
           request->owner_policy.minimum_run_pages == 0U &&
           request->owner_policy.maximum_runs_per_pass == 0U &&
           request->owner_policy.reserved == 0U &&
           request->shared_retained_page_limit == 0U;
  }
  return request->kind == NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM &&
         request->shared_retained_page_limit <=
             NALLOC_EXTENT_RETENTION_PAGE_CAPACITY &&
         nalloc_retention_policy_is_canonical(&request->owner_policy);
}

bool nalloc_node_maintenance_initialize(nalloc_node_maintenance *maintenance) {
  if (maintenance == NULL) {
    return false;
  }
  atomic_init(&maintenance->request, UINT64_C(0));
  atomic_init(&maintenance->owner_policy, UINT64_C(0));
  atomic_init(&maintenance->shared_retained_page_limit, UINT64_C(0));
  (void)memset(maintenance->padding, 0, sizeof(maintenance->padding));
  return true;
}

bool nalloc_node_maintenance_atomics_are_lock_free(
    const nalloc_node_maintenance *maintenance,
    const nalloc_owner_registry_record *owner) {
  return maintenance != NULL && owner != NULL &&
         atomic_is_lock_free(&maintenance->request) &&
         atomic_is_lock_free(&maintenance->owner_policy) &&
         atomic_is_lock_free(&maintenance->shared_retained_page_limit) &&
         atomic_is_lock_free(&owner->maintenance_page_limit) &&
         atomic_is_lock_free(&owner->maintenance_report);
}

static nalloc_node_maintenance_status nalloc_node_maintenance_next_generation(
    const nalloc_node_maintenance *maintenance, uint32_t *generation) {
  nalloc_node_maintenance_control control;
  const uint64_t raw =
      atomic_load_explicit(&maintenance->request, memory_order_acquire);
  if (!nalloc_node_maintenance_request_unpack(raw, &control) ||
      control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_PUBLISHING) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (control.generation == NALLOC_NODE_MAINTENANCE_GENERATION_MAX) {
    return NALLOC_NODE_MAINTENANCE_GENERATION_EXHAUSTED;
  }
  *generation = control.generation + UINT32_C(1);
  return NALLOC_NODE_MAINTENANCE_READY;
}

static uint32_t nalloc_node_maintenance_registry_generation(
    const nalloc_owner_registry_record *owner) {
  nalloc_owner_registry_snapshot snapshot;
  uint16_t slot = 0U;
  uint32_t generation = 0U;
  if (!nalloc_owner_registry_snapshot_read(owner, &snapshot) ||
      (snapshot.state != NALLOC_OWNER_REGISTRY_ACTIVE &&
       snapshot.state != NALLOC_OWNER_REGISTRY_ABANDONED) ||
      !nalloc_owner_registry_token_decode(snapshot.token, &slot, &generation)) {
    return 0U;
  }
  (void)slot;
  return generation;
}

static void nalloc_node_maintenance_publish_owner_limits(
    nalloc_owner_registry_record *owners, uint16_t owner_count,
    const nalloc_retention_policy *owner_policies) {
  for (uint16_t index = 0U; index < owner_count; ++index) {
    const uint32_t owner_generation =
        nalloc_node_maintenance_registry_generation(&owners[index]);
    const uint16_t page_limit =
        owner_policies == NULL ? 0U : owner_policies[index].retained_page_limit;
    const uint64_t owner_limit = owner_generation == 0U
                                     ? 0U
                                     : nalloc_node_maintenance_owner_limit_pack(
                                           owner_generation, page_limit);
    atomic_store_explicit(&owners[index].maintenance_page_limit, owner_limit,
                          memory_order_release);
  }
}

static nalloc_node_maintenance_status nalloc_node_maintenance_publish(
    nalloc_node_maintenance *maintenance, nalloc_owner_registry_record *owners,
    uint16_t owner_count, nalloc_node_maintenance_request_kind kind,
    uint64_t retained_page_limit, const nalloc_retention_policy *owner_policy,
    const nalloc_retention_policy *owner_policies,
    uint32_t shared_retained_page_limit, uint32_t *generation) {
  if (maintenance == NULL || generation == NULL ||
      owner_count > NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      retained_page_limit > NALLOC_NODE_RETENTION_PAGE_CAPACITY ||
      shared_retained_page_limit > NALLOC_EXTENT_RETENTION_PAGE_CAPACITY ||
      (owner_count != 0U && owners == NULL) ||
      (kind != NALLOC_NODE_MAINTENANCE_REQUEST_REPORT &&
       kind != NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT) {
    if (owner_policy != NULL || owner_policies != NULL ||
        shared_retained_page_limit != 0U) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
  } else {
    if (owner_policy == NULL || owner_policy->retained_page_limit != 0U ||
        !nalloc_retention_policy_is_canonical(owner_policy) ||
        (owner_count != 0U && owner_policies == NULL)) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
    for (uint16_t index = 0U; index < owner_count; ++index) {
      if (!nalloc_node_maintenance_policy_matches(&owner_policies[index],
                                                  owner_policy)) {
        return NALLOC_NODE_MAINTENANCE_INVALID;
      }
    }
  }

  uint32_t next_generation = 0U;
  const nalloc_node_maintenance_status next =
      nalloc_node_maintenance_next_generation(maintenance, &next_generation);
  if (next != NALLOC_NODE_MAINTENANCE_READY) {
    return next;
  }

  atomic_store_explicit(
      &maintenance->request,
      nalloc_node_maintenance_request_pack(
          NALLOC_NODE_MAINTENANCE_REQUEST_PUBLISHING, next_generation, 0U),
      memory_order_release);
  atomic_store_explicit(&maintenance->owner_policy,
                        owner_policy == NULL
                            ? 0U
                            : nalloc_node_maintenance_policy_pack(owner_policy),
                        memory_order_release);
  atomic_store_explicit(&maintenance->shared_retained_page_limit,
                        shared_retained_page_limit, memory_order_release);
  if (kind == NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM) {
    nalloc_node_maintenance_publish_owner_limits(owners, owner_count,
                                                 owner_policies);
  }
  atomic_store_explicit(&maintenance->request,
                        nalloc_node_maintenance_request_pack(
                            kind, next_generation, retained_page_limit),
                        memory_order_release);
  *generation = next_generation;
  return NALLOC_NODE_MAINTENANCE_READY;
}

nalloc_node_maintenance_status nalloc_node_maintenance_publish_report_request(
    nalloc_node_maintenance *maintenance, uint64_t retained_page_limit,
    uint32_t *generation) {
  return nalloc_node_maintenance_publish(
      maintenance, NULL, 0U, NALLOC_NODE_MAINTENANCE_REQUEST_REPORT,
      retained_page_limit, NULL, NULL, 0U, generation);
}

nalloc_node_maintenance_status nalloc_node_maintenance_publish_reclaim_request(
    nalloc_node_maintenance *maintenance, nalloc_owner_registry_record *owners,
    uint16_t owner_count, uint64_t retained_page_limit,
    const nalloc_retention_policy *owner_policy,
    const nalloc_retention_policy *owner_policies,
    uint32_t shared_retained_page_limit, uint32_t *generation) {
  return nalloc_node_maintenance_publish(
      maintenance, owners, owner_count, NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM,
      retained_page_limit, owner_policy, owner_policies,
      shared_retained_page_limit, generation);
}

nalloc_node_maintenance_status
nalloc_node_maintenance_complete(nalloc_node_maintenance *maintenance,
                                 uint32_t generation) {
  if (maintenance == NULL || generation == 0U ||
      generation > NALLOC_NODE_MAINTENANCE_GENERATION_MAX) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  nalloc_node_maintenance_control control;
  const uint64_t raw =
      atomic_load_explicit(&maintenance->request, memory_order_acquire);
  if (!nalloc_node_maintenance_request_unpack(raw, &control)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (control.generation != generation ||
      control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_PUBLISHING) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  if (control.kind != NALLOC_NODE_MAINTENANCE_REQUEST_NONE) {
    atomic_store_explicit(
        &maintenance->request,
        nalloc_node_maintenance_request_pack(
            NALLOC_NODE_MAINTENANCE_REQUEST_NONE, generation, 0U),
        memory_order_release);
  }
  return NALLOC_NODE_MAINTENANCE_READY;
}

nalloc_node_maintenance_status
nalloc_node_maintenance_request_read(const nalloc_node_maintenance *maintenance,
                                     nalloc_node_maintenance_request *request) {
  if (maintenance == NULL || request == NULL) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  const uint64_t first =
      atomic_load_explicit(&maintenance->request, memory_order_acquire);
  nalloc_node_maintenance_control control;
  if (!nalloc_node_maintenance_request_unpack(first, &control)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_PUBLISHING) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }

  nalloc_node_maintenance_request decoded = {
      .retained_page_limit = control.retained_page_limit,
      .generation = control.generation,
      .kind = control.kind,
  };
  if (control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_NONE ||
      control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT) {
    if (control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT &&
        !nalloc_node_maintenance_request_is_canonical(&decoded)) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
    *request = decoded;
    return NALLOC_NODE_MAINTENANCE_READY;
  }

  const uint64_t policy_raw =
      atomic_load_explicit(&maintenance->owner_policy, memory_order_acquire);
  const uint64_t shared_raw = atomic_load_explicit(
      &maintenance->shared_retained_page_limit, memory_order_acquire);
  const uint64_t second =
      atomic_load_explicit(&maintenance->request, memory_order_acquire);
  if (first != second) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  decoded.shared_retained_page_limit = (uint32_t)shared_raw;
  if ((shared_raw >> 32U) != 0U ||
      !nalloc_node_maintenance_policy_unpack(policy_raw, 0U,
                                             &decoded.owner_policy) ||
      !nalloc_node_maintenance_request_is_canonical(&decoded)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  *request = decoded;
  return NALLOC_NODE_MAINTENANCE_READY;
}

nalloc_node_maintenance_status nalloc_node_maintenance_owner_request_read(
    const nalloc_node_maintenance *maintenance,
    const nalloc_owner_registry_record *owner, nalloc_owner_token owner_token,
    nalloc_node_maintenance_request *request) {
  if (maintenance == NULL || owner == NULL || request == NULL) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  const uint64_t first =
      atomic_load_explicit(&maintenance->request, memory_order_acquire);
  nalloc_node_maintenance_control control;
  if (!nalloc_node_maintenance_request_unpack(first, &control)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_NONE ||
      control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_PUBLISHING) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }

  uint16_t slot = 0U;
  uint32_t owner_generation = 0U;
  if (!nalloc_owner_registry_token_decode(owner_token, &slot,
                                          &owner_generation) ||
      !nalloc_node_maintenance_owner_matches(owner, owner_token, true)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  (void)slot;

  const uint64_t prior_report =
      atomic_load_explicit(&owner->maintenance_report, memory_order_acquire);
  if (prior_report != 0U) {
    nalloc_node_maintenance_packed_report decoded_report;
    if (!nalloc_node_maintenance_report_unpack(prior_report, &decoded_report)) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
    if (decoded_report.request_generation == control.generation &&
        decoded_report.owner_generation == owner_generation) {
      return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
    }
  }

  nalloc_node_maintenance_request decoded = {
      .retained_page_limit = control.retained_page_limit,
      .generation = control.generation,
      .kind = control.kind,
  };
  if (control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT) {
    if (!nalloc_node_maintenance_request_is_canonical(&decoded)) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
    *request = decoded;
    return NALLOC_NODE_MAINTENANCE_READY;
  }

  const uint64_t owner_limit_raw = atomic_load_explicit(
      &owner->maintenance_page_limit, memory_order_acquire);
  const uint64_t policy_raw =
      atomic_load_explicit(&maintenance->owner_policy, memory_order_acquire);
  const uint64_t shared_raw = atomic_load_explicit(
      &maintenance->shared_retained_page_limit, memory_order_acquire);
  const uint64_t second =
      atomic_load_explicit(&maintenance->request, memory_order_acquire);
  if (first != second) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  if (owner_limit_raw == 0U) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  nalloc_node_maintenance_owner_limit owner_limit;
  if (!nalloc_node_maintenance_owner_limit_unpack(owner_limit_raw,
                                                  &owner_limit)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (owner_limit.owner_generation != owner_generation) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  decoded.shared_retained_page_limit = (uint32_t)shared_raw;
  if ((shared_raw >> 32U) != 0U ||
      !nalloc_node_maintenance_policy_unpack(
          policy_raw, owner_limit.retained_page_limit, &decoded.owner_policy)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (!nalloc_node_maintenance_request_is_canonical(&decoded)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  *request = decoded;
  return NALLOC_NODE_MAINTENANCE_READY;
}

nalloc_node_maintenance_status nalloc_node_maintenance_owner_report_publish(
    nalloc_owner_registry_record *owner, nalloc_owner_token owner_token,
    const nalloc_node_maintenance_request *request, uint16_t retained_pages,
    nalloc_retention_outcome outcome) {
  uint16_t slot = 0U;
  uint32_t owner_generation = 0U;
  if (owner == NULL || retained_pages > NALLOC_RETENTION_OWNER_PAGE_CAPACITY ||
      outcome > NALLOC_RETENTION_INVALID ||
      !nalloc_node_maintenance_request_is_canonical(request) ||
      (request->kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT &&
       outcome != NALLOC_RETENTION_OK) ||
      !nalloc_owner_registry_token_decode(owner_token, &slot,
                                          &owner_generation) ||
      !nalloc_node_maintenance_owner_matches(owner, owner_token, true)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  (void)slot;
  const uint64_t packed = nalloc_node_maintenance_report_pack(
      request->generation, owner_generation, retained_pages, outcome);
  const uint64_t prior =
      atomic_load_explicit(&owner->maintenance_report, memory_order_relaxed);
  if (prior != 0U) {
    nalloc_node_maintenance_packed_report decoded;
    if (!nalloc_node_maintenance_report_unpack(prior, &decoded)) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
    if (decoded.request_generation == request->generation &&
        decoded.owner_generation == owner_generation && prior != packed) {
      return NALLOC_NODE_MAINTENANCE_INVALID;
    }
  }
  atomic_store_explicit(&owner->maintenance_report, packed,
                        memory_order_release);
  return NALLOC_NODE_MAINTENANCE_READY;
}

nalloc_node_maintenance_status nalloc_node_maintenance_owner_report_read(
    const nalloc_owner_registry_record *owner, nalloc_owner_token owner_token,
    uint32_t generation, nalloc_node_maintenance_report *report) {
  uint16_t slot = 0U;
  uint32_t owner_generation = 0U;
  if (owner == NULL || report == NULL || generation == 0U ||
      generation > NALLOC_NODE_MAINTENANCE_GENERATION_MAX ||
      !nalloc_owner_registry_token_decode(owner_token, &slot,
                                          &owner_generation)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  (void)slot;
  if (!nalloc_node_maintenance_owner_matches(owner, owner_token, false)) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  const uint64_t raw =
      atomic_load_explicit(&owner->maintenance_report, memory_order_acquire);
  if (raw == 0U) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  nalloc_node_maintenance_packed_report decoded;
  if (!nalloc_node_maintenance_report_unpack(raw, &decoded)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if (decoded.request_generation != generation ||
      decoded.owner_generation != owner_generation) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  *report = (nalloc_node_maintenance_report){
      .generation = decoded.request_generation,
      .retained_pages = decoded.retained_pages,
      .outcome = decoded.outcome,
      .reserved = 0U,
  };
  return NALLOC_NODE_MAINTENANCE_READY;
}

static nalloc_owner_retention nalloc_node_maintenance_unavailable_owner(void) {
  return (nalloc_owner_retention){
      .retained_pages = NALLOC_RETENTION_OWNER_PAGE_CAPACITY,
      .protected_pages = 0U,
      .eligible = 0U,
      .reserved = {0U, 0U, 0U},
  };
}

// Slot and generation are distinct packed registry dimensions.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_owner_retention nalloc_node_maintenance_collect_owner(
    const nalloc_owner_registry_record *owner, uint16_t slot,
    uint32_t generation, nalloc_node_maintenance_request_kind request_kind) {
  nalloc_owner_registry_snapshot before;
  if (!nalloc_owner_registry_snapshot_read(owner, &before)) {
    return nalloc_node_maintenance_unavailable_owner();
  }
  uint32_t token_generation = 0U;
  if (before.state != NALLOC_OWNER_REGISTRY_UNINITIALIZED) {
    if (nalloc_owner_registry_token_slot(before.token) != slot) {
      return nalloc_node_maintenance_unavailable_owner();
    }
    token_generation = before.token.value >> NALLOC_OWNER_REGISTRY_SLOT_BITS;
  }
  if (before.state == NALLOC_OWNER_REGISTRY_UNINITIALIZED ||
      before.state == NALLOC_OWNER_REGISTRY_AVAILABLE) {
    nalloc_owner_registry_snapshot after;
    if (!nalloc_owner_registry_snapshot_read(owner, &after) ||
        after.raw != before.raw) {
      return nalloc_node_maintenance_unavailable_owner();
    }
    return (nalloc_owner_retention){0};
  }

  if (before.state != NALLOC_OWNER_REGISTRY_ACTIVE &&
      before.state != NALLOC_OWNER_REGISTRY_ABANDONED) {
    return nalloc_node_maintenance_unavailable_owner();
  }
  const uint64_t raw =
      atomic_load_explicit(&owner->maintenance_report, memory_order_acquire);
  nalloc_node_maintenance_packed_report report;
  nalloc_owner_registry_snapshot after;
  if (!nalloc_node_maintenance_report_unpack(raw, &report) ||
      report.request_generation != generation ||
      report.owner_generation != token_generation ||
      !nalloc_owner_registry_snapshot_read(owner, &after) ||
      after.raw != before.raw || report.outcome == NALLOC_RETENTION_INVALID ||
      (request_kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT &&
       report.outcome != NALLOC_RETENTION_OK)) {
    return nalloc_node_maintenance_unavailable_owner();
  }
  const bool quarantined = report.outcome == NALLOC_RETENTION_QUARANTINED;
  return (nalloc_owner_retention){
      .retained_pages = report.retained_pages,
      .protected_pages = quarantined ? report.retained_pages : 0U,
      .eligible = before.state == NALLOC_OWNER_REGISTRY_ACTIVE && !quarantined
                      ? UINT8_C(1)
                      : 0U,
      .reserved = {0U, 0U, 0U},
  };
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_node_maintenance_status nalloc_node_maintenance_collect_owner_reports(
    const nalloc_node_maintenance *maintenance,
    const nalloc_owner_registry_record *owners, uint16_t first_slot,
    uint16_t owner_count, uint32_t generation,
    nalloc_owner_retention *retention) {
  if (maintenance == NULL ||
      first_slot >= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      owner_count >
          (uint16_t)(NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - first_slot) ||
      generation == 0U || generation > NALLOC_NODE_MAINTENANCE_GENERATION_MAX ||
      (owner_count != 0U && (owners == NULL || retention == NULL))) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  nalloc_node_maintenance_control control;
  const uint64_t request =
      atomic_load_explicit(&maintenance->request, memory_order_acquire);
  if (!nalloc_node_maintenance_request_unpack(request, &control)) {
    return NALLOC_NODE_MAINTENANCE_INVALID;
  }
  if ((control.kind != NALLOC_NODE_MAINTENANCE_REQUEST_REPORT &&
       control.kind != NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM) ||
      control.generation != generation) {
    return NALLOC_NODE_MAINTENANCE_NO_REQUEST;
  }
  for (uint16_t index = 0U; index < owner_count; ++index) {
    retention[index] = nalloc_node_maintenance_collect_owner(
        &owners[index], (uint16_t)(first_slot + index), generation,
        control.kind);
  }
  return NALLOC_NODE_MAINTENANCE_READY;
}

bool nalloc_node_maintenance_is_canonical(
    const nalloc_node_maintenance *maintenance,
    const nalloc_owner_registry_record *owners, uint16_t owner_count) {
  if (maintenance == NULL ||
      owner_count > NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      (owner_count != 0U && owners == NULL)) {
    return false;
  }
  const uint64_t request_raw =
      atomic_load_explicit(&maintenance->request, memory_order_acquire);
  const uint64_t policy_raw =
      atomic_load_explicit(&maintenance->owner_policy, memory_order_acquire);
  const uint64_t shared_raw = atomic_load_explicit(
      &maintenance->shared_retained_page_limit, memory_order_acquire);
  nalloc_node_maintenance_control control;
  nalloc_retention_policy policy;
  if (!nalloc_node_maintenance_request_unpack(request_raw, &control) ||
      (policy_raw & NALLOC_NODE_MAINTENANCE_POLICY_RESERVED_MASK) != 0U ||
      (shared_raw >> 32U) != 0U ||
      shared_raw > NALLOC_EXTENT_RETENTION_PAGE_CAPACITY) {
    return false;
  }
  if (control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_REPORT &&
      (policy_raw != 0U || shared_raw != 0U)) {
    return false;
  }
  if (control.kind == NALLOC_NODE_MAINTENANCE_REQUEST_RECLAIM &&
      (!nalloc_node_maintenance_policy_unpack(policy_raw, 0U, &policy) ||
       !nalloc_retention_policy_is_canonical(&policy))) {
    return false;
  }
  for (size_t index = 0U; index < sizeof(maintenance->padding); ++index) {
    if (maintenance->padding[index] != 0U) {
      return false;
    }
  }
  for (uint16_t index = 0U; index < owner_count; ++index) {
    const uint64_t owner_limit = atomic_load_explicit(
        &owners[index].maintenance_page_limit, memory_order_relaxed);
    const uint64_t report = atomic_load_explicit(
        &owners[index].maintenance_report, memory_order_relaxed);
    nalloc_node_maintenance_owner_limit decoded_owner_limit;
    nalloc_node_maintenance_packed_report decoded_report;
    if ((owner_limit != 0U && !nalloc_node_maintenance_owner_limit_unpack(
                                  owner_limit, &decoded_owner_limit)) ||
        (report != 0U &&
         !nalloc_node_maintenance_report_unpack(report, &decoded_report))) {
      return false;
    }
  }
  return true;
}
