#ifndef NALLOC_INTERNAL_METADATA_TRANSACTION_H
#define NALLOC_INTERNAL_METADATA_TRANSACTION_H

#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/metadata_commit.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_metadata_transaction_outcome;

#define NALLOC_METADATA_TRANSACTION_READY UINT8_C(0)
#define NALLOC_METADATA_TRANSACTION_SKIPPED UINT8_C(1)
#define NALLOC_METADATA_TRANSACTION_RETRYABLE UINT8_C(2)
#define NALLOC_METADATA_TRANSACTION_QUARANTINED UINT8_C(3)
#define NALLOC_METADATA_TRANSACTION_INVALID UINT8_C(4)

typedef struct {
  nalloc_metadata_transaction_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_metadata_transaction_result;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_metadata_transaction_result) == 2U);
#else
_Static_assert(sizeof(nalloc_metadata_transaction_result) == 2U,
               "metadata transaction results must remain compact");
#endif

typedef nalloc_vm_status (*nalloc_metadata_initializer_fn)(void *context,
                                                           uintptr_t address,
                                                           size_t bytes);

/* Address and bytes identify one native-page-aligned commit unit. The
 * initializer owns no publication beyond that private unit and must not call
 * the allocator. This function never retries or waits for another owner. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_metadata_transaction_execute(nalloc_metadata_commit_record *record,
                                    nalloc_owner_token owner,
                                    const nalloc_vm_backend *backend,
                                    uintptr_t address, size_t bytes,
                                    nalloc_metadata_initializer_fn initializer,
                                    void *initializer_context);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
