#include "nalloc/internal/metadata_transaction.h"

/* A named packing point lets Clang fold repeated two-byte return sequences. */
static nalloc_metadata_transaction_result
nalloc_metadata_transaction_pack(nalloc_metadata_transaction_outcome outcome,
                                 nalloc_vm_status operation_status) {
  return (nalloc_metadata_transaction_result){outcome, operation_status};
}

static bool nalloc_metadata_transaction_range_is_valid(uintptr_t address,
                                                       size_t bytes) {
  uintptr_t end = 0U;
  return address != 0U && nalloc_size_is_power_of_two(bytes) &&
         address % bytes == 0U &&
         nalloc_uintptr_try_range_end(address, bytes, &end);
}

static nalloc_metadata_transaction_result
nalloc_metadata_transaction_from_try(nalloc_metadata_commit_try_result result) {
  switch (result) {
  case NALLOC_METADATA_COMMIT_READY:
    return nalloc_metadata_transaction_pack(NALLOC_METADATA_TRANSACTION_READY,
                                            NALLOC_VM_OK);
  case NALLOC_METADATA_COMMIT_SKIP:
    return nalloc_metadata_transaction_pack(NALLOC_METADATA_TRANSACTION_SKIPPED,
                                            NALLOC_VM_OK);
  case NALLOC_METADATA_COMMIT_QUARANTINED:
  case NALLOC_METADATA_COMMIT_GENERATION_EXHAUSTED:
    return nalloc_metadata_transaction_pack(
        NALLOC_METADATA_TRANSACTION_QUARANTINED, NALLOC_VM_OK);
  default:
    return nalloc_metadata_transaction_pack(NALLOC_METADATA_TRANSACTION_INVALID,
                                            NALLOC_VM_INVALID_ARGUMENT);
  }
}

nalloc_metadata_transaction_result nalloc_metadata_transaction_execute(
    nalloc_metadata_commit_record *record, nalloc_owner_token owner,
    const nalloc_vm_backend *backend, uintptr_t address, size_t bytes,
    nalloc_metadata_initializer_fn initializer, void *initializer_context) {
  if (record == NULL || !nalloc_owner_token_is_valid(owner) ||
      !nalloc_vm_backend_is_complete(backend) || initializer == NULL ||
      !nalloc_metadata_transaction_range_is_valid(address, bytes)) {
    return nalloc_metadata_transaction_pack(NALLOC_METADATA_TRANSACTION_INVALID,
                                            NALLOC_VM_INVALID_ARGUMENT);
  }

  nalloc_metadata_commit_stamp stamp;
  const nalloc_metadata_commit_try_result begin =
      nalloc_metadata_commit_try_begin(record, owner, &stamp);
  if (begin != NALLOC_METADATA_COMMIT_ACQUIRED) {
    return nalloc_metadata_transaction_from_try(begin);
  }

  nalloc_vm_status status = nalloc_vm_commit(backend, address, bytes);
  if (status != NALLOC_VM_OK) {
    const nalloc_metadata_commit_result quarantine =
        nalloc_metadata_commit_quarantine(record, stamp,
                                          NALLOC_METADATA_COMMITTING);
    return nalloc_metadata_transaction_pack(
        quarantine == NALLOC_METADATA_COMMIT_OK
            ? NALLOC_METADATA_TRANSACTION_QUARANTINED
            : NALLOC_METADATA_TRANSACTION_INVALID,
        status);
  }

  status = initializer(initializer_context, address, bytes);
  if (status == NALLOC_VM_OK) {
    return nalloc_metadata_transaction_pack(
        nalloc_metadata_commit_publish(record, stamp) ==
                NALLOC_METADATA_COMMIT_OK
            ? NALLOC_METADATA_TRANSACTION_READY
            : NALLOC_METADATA_TRANSACTION_INVALID,
        NALLOC_VM_OK);
  }

  if (nalloc_metadata_commit_begin_rollback(record, stamp) !=
      NALLOC_METADATA_COMMIT_OK) {
    return nalloc_metadata_transaction_pack(NALLOC_METADATA_TRANSACTION_INVALID,
                                            status);
  }
  const nalloc_vm_status cleanup = nalloc_vm_decommit(backend, address, bytes);
  if (cleanup == NALLOC_VM_OK) {
    return nalloc_metadata_transaction_pack(
        nalloc_metadata_commit_finish_rollback(record, stamp) ==
                NALLOC_METADATA_COMMIT_OK
            ? NALLOC_METADATA_TRANSACTION_RETRYABLE
            : NALLOC_METADATA_TRANSACTION_INVALID,
        status);
  }
  const nalloc_metadata_commit_result quarantine =
      nalloc_metadata_commit_quarantine(record, stamp,
                                        NALLOC_METADATA_ROLLING_BACK);
  return nalloc_metadata_transaction_pack(
      quarantine == NALLOC_METADATA_COMMIT_OK
          ? NALLOC_METADATA_TRANSACTION_QUARANTINED
          : NALLOC_METADATA_TRANSACTION_INVALID,
      cleanup);
}
