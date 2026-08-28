#include "nalloc/internal/process_runtime.h"

static nalloc_process_result
nalloc_process_result_make(nalloc_process_outcome outcome,
                           nalloc_vm_status operation_status) {
  return (nalloc_process_result){outcome, operation_status};
}

static bool
nalloc_process_runtime_has_resources(const nalloc_process_runtime *runtime) {
  return runtime != NULL &&
         (nalloc_geometry_layout_has_reservations(&runtime->layout) ||
          nalloc_node_pool_has_reservation(&runtime->node_pool) ||
          nalloc_large_pool_has_reservation(&runtime->large_pool));
}

static nalloc_vm_status
nalloc_process_release_resources(nalloc_process_runtime *runtime) {
  nalloc_vm_status first_failure = NALLOC_VM_OK;
  if (nalloc_large_pool_has_reservation(&runtime->large_pool)) {
    const nalloc_vm_status status =
        nalloc_large_pool_release(runtime->backend, &runtime->large_pool);
    if (status != NALLOC_VM_OK) {
      first_failure = status;
    }
  }
  if (nalloc_node_pool_has_reservation(&runtime->node_pool)) {
    const nalloc_vm_status status =
        nalloc_node_pool_release(runtime->backend, &runtime->node_pool);
    if (first_failure == NALLOC_VM_OK && status != NALLOC_VM_OK) {
      first_failure = status;
    }
  }
  if (nalloc_geometry_layout_has_reservations(&runtime->layout)) {
    const nalloc_vm_status status =
        nalloc_geometry_layout_release(runtime->backend, &runtime->layout);
    if (first_failure == NALLOC_VM_OK && status != NALLOC_VM_OK) {
      first_failure = status;
    }
  }
  return first_failure;
}

static nalloc_process_result
nalloc_process_bootstrap_failed(nalloc_process_runtime *runtime,
                                nalloc_vm_status operation_status) {
  const nalloc_vm_status cleanup = nalloc_process_release_resources(runtime);
  if (nalloc_process_runtime_has_resources(runtime)) {
    return nalloc_process_result_make(NALLOC_PROCESS_BOOTSTRAP_CLEANUP_REQUIRED,
                                      cleanup == NALLOC_VM_OK ? operation_status
                                                              : cleanup);
  }
  *runtime = (nalloc_process_runtime){0};
  return nalloc_process_result_make(NALLOC_PROCESS_BOOTSTRAP_FAILED,
                                    operation_status);
}

static void nalloc_process_bind_contexts(nalloc_process_runtime *runtime) {
  runtime->small = (nalloc_small_runtime){
      &runtime->layout,
      &runtime->node_pool,
      runtime->backend,
      runtime->density,
      &runtime->large,
      NALLOC_PROCESS_CLAIM_ATTEMPT_BUDGET,
      0U,
  };
  runtime->medium = (nalloc_medium_runtime){
      &runtime->layout,
      &runtime->node_pool,
      runtime->backend,
      NALLOC_PROCESS_CLAIM_ATTEMPT_BUDGET,
      0U,
  };
  runtime->large = (nalloc_large_runtime){
      &runtime->layout,
      &runtime->large_pool,
      runtime->backend,
  };
  runtime->allocation = (nalloc_allocation_runtime){
      &runtime->small,
      &runtime->medium,
      &runtime->large,
      nalloc_allocation_policy_default(),
  };
}

nalloc_process_result
nalloc_process_runtime_bootstrap(const nalloc_vm_backend *backend,
                                 nalloc_geometry_profile preferred_profile,
                                 nalloc_process_runtime *runtime) {
  if (runtime == NULL || !nalloc_vm_backend_is_complete(backend) ||
      preferred_profile >= NALLOC_GEOMETRY_PROFILE_COUNT ||
      nalloc_process_runtime_has_resources(runtime) ||
      runtime->backend != NULL || runtime->allocation.small != NULL) {
    return nalloc_process_result_make(NALLOC_PROCESS_BOOTSTRAP_INVALID,
                                      NALLOC_VM_INVALID_ARGUMENT);
  }

  *runtime = (nalloc_process_runtime){0};
  runtime->backend = backend;
  const nalloc_vm_status geometry = nalloc_geometry_layout_bootstrap(
      backend, preferred_profile, &runtime->layout);
  if (geometry != NALLOC_VM_OK) {
    return nalloc_process_bootstrap_failed(runtime, geometry);
  }
  if (runtime->layout.ordinary_chunk_count % NALLOC_CHUNK_CLAIM_CAPACITY !=
      0U) {
    return nalloc_process_bootstrap_failed(runtime, NALLOC_VM_UNSUPPORTED);
  }
  const uint32_t group_count =
      runtime->layout.ordinary_chunk_count / NALLOC_CHUNK_CLAIM_CAPACITY;
  const nalloc_node_pool_result node = nalloc_node_pool_bootstrap(
      backend, &runtime->layout,
      (nalloc_node_pool_config){
          .first_group = 0U,
          .group_count = group_count,
          .first_slot = 0U,
          .slot_count = NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX,
      },
      &runtime->node_pool);
  if (node.outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY) {
    return nalloc_process_bootstrap_failed(runtime, node.operation_status);
  }
  const nalloc_large_pool_result large = nalloc_large_pool_bootstrap(
      backend, &runtime->layout, &runtime->large_pool);
  if (large.outcome != NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
    return nalloc_process_bootstrap_failed(runtime, large.operation_status);
  }

  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_size_class_record *record =
        nalloc_size_class_record_for(nalloc_class_id_make(value));
    const uint16_t slot_count = nalloc_size_class_slot_count(record);
    runtime->density[value] = (nalloc_small_slab_density_policy){
        .dense_min_live =
            (uint16_t)(((uint32_t)slot_count * UINT32_C(3) + UINT32_C(3)) /
                       UINT32_C(4)),
        .allow_sparse_fallback = false,
        .reserved = 0U,
    };
  }
  nalloc_process_bind_contexts(runtime);
  if (!nalloc_process_runtime_is_ready(runtime)) {
    return nalloc_process_bootstrap_failed(runtime, NALLOC_VM_UNSUPPORTED);
  }
  return nalloc_process_result_make(NALLOC_PROCESS_BOOTSTRAP_READY,
                                    NALLOC_VM_OK);
}

bool nalloc_process_runtime_is_ready(const nalloc_process_runtime *runtime) {
  if (runtime == NULL || runtime->backend == NULL ||
      runtime->small.layout != &runtime->layout ||
      runtime->small.pool != &runtime->node_pool ||
      runtime->medium.layout != &runtime->layout ||
      runtime->medium.pool != &runtime->node_pool ||
      runtime->large.layout != &runtime->layout ||
      runtime->large.pool != &runtime->large_pool ||
      runtime->allocation.small != &runtime->small ||
      runtime->allocation.medium != &runtime->medium ||
      runtime->allocation.large != &runtime->large ||
      runtime->node_pool.first_group != 0U ||
      runtime->node_pool.first_slot != 0U ||
      runtime->node_pool.slot_count != NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      runtime->node_pool.group_count !=
          runtime->layout.ordinary_chunk_count / NALLOC_CHUNK_CLAIM_CAPACITY) {
    return false;
  }
  return nalloc_allocation_runtime_is_canonical(&runtime->allocation);
}

nalloc_vm_status
nalloc_process_runtime_release(nalloc_process_runtime *runtime) {
  if (runtime == NULL || runtime->backend == NULL ||
      !nalloc_process_runtime_has_resources(runtime)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const nalloc_vm_status status = nalloc_process_release_resources(runtime);
  if (!nalloc_process_runtime_has_resources(runtime)) {
    *runtime = (nalloc_process_runtime){0};
  }
  return status;
}
