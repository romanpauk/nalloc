#ifndef NALLOC_INTERNAL_METADATA_COMMIT_H
#define NALLOC_INTERNAL_METADATA_COMMIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus)
#include <stdatomic.h>
#endif

#include "nalloc/internal/base.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_metadata_commit_state;

#define NALLOC_METADATA_UNCOMMITTED UINT8_C(0)
#define NALLOC_METADATA_COMMITTING UINT8_C(1)
#define NALLOC_METADATA_COMMITTED UINT8_C(2)
#define NALLOC_METADATA_ROLLING_BACK UINT8_C(3)
#define NALLOC_METADATA_QUARANTINED UINT8_C(4)

typedef uint8_t nalloc_metadata_commit_try_result;

#define NALLOC_METADATA_COMMIT_ACQUIRED UINT8_C(0)
#define NALLOC_METADATA_COMMIT_READY UINT8_C(1)
#define NALLOC_METADATA_COMMIT_SKIP UINT8_C(2)
#define NALLOC_METADATA_COMMIT_QUARANTINED UINT8_C(3)
#define NALLOC_METADATA_COMMIT_TRY_INVALID UINT8_C(4)
#define NALLOC_METADATA_COMMIT_GENERATION_EXHAUSTED UINT8_C(5)

typedef uint8_t nalloc_metadata_commit_result;

#define NALLOC_METADATA_COMMIT_OK UINT8_C(0)
#define NALLOC_METADATA_COMMIT_INVALID UINT8_C(1)
#define NALLOC_METADATA_COMMIT_STATE_MISMATCH UINT8_C(2)

#define NALLOC_METADATA_COMMIT_GENERATION_MAX UINT32_C(0x1fffffff)
#define NALLOC_METADATA_COMMIT_RECORD_BYTES ((size_t)UINT32_C(8))

#if defined(__cplusplus)
typedef struct nalloc_metadata_commit_record nalloc_metadata_commit_record;
#else
typedef _Atomic uint64_t nalloc_metadata_commit_atomic_word;

typedef struct {
  NALLOC_ALIGNAS(8) nalloc_metadata_commit_atomic_word word;
} nalloc_metadata_commit_record;

_Static_assert(sizeof(nalloc_metadata_commit_record) ==
                   NALLOC_METADATA_COMMIT_RECORD_BYTES,
               "metadata commit record must remain eight bytes");
_Static_assert(_Alignof(nalloc_metadata_commit_record) == sizeof(uint64_t),
               "metadata commit records must remain densely arrayable");
_Static_assert(sizeof(nalloc_metadata_commit_atomic_word) == sizeof(uint64_t),
               "metadata commit atomics must remain compact");
#endif

typedef struct {
  nalloc_owner_token owner;
  uint32_t generation;
} nalloc_metadata_commit_stamp;

typedef struct {
  uint64_t raw;
  nalloc_owner_token owner;
  uint32_t generation;
  nalloc_metadata_commit_state state;
} nalloc_metadata_commit_snapshot;

/* Initialization is single-threaded. Fresh zero-filled state pages already
 * contain the canonical UNCOMMITTED representation. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_metadata_commit_initialize(nalloc_metadata_commit_record *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_metadata_commit_array_initialize(nalloc_metadata_commit_record *records,
                                        size_t record_count);
bool nalloc_metadata_commit_atomic_is_lock_free(
    const nalloc_metadata_commit_record *record);

/* Exactly one caller acquires an UNCOMMITTED unit. COMMITTING and
 * ROLLING_BACK are returned as SKIP immediately; this API never polls. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_commit_try_result
nalloc_metadata_commit_try_begin(nalloc_metadata_commit_record *record,
                                 nalloc_owner_token owner,
                                 nalloc_metadata_commit_stamp *stamp);

/* Publish only after the VM commit and complete metadata initialization. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_commit_result
nalloc_metadata_commit_publish(nalloc_metadata_commit_record *record,
                               nalloc_metadata_commit_stamp stamp);

/* Abort is valid only before any possibly state-changing VM operation. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_commit_result
nalloc_metadata_commit_abort_unstarted(nalloc_metadata_commit_record *record,
                                       nalloc_metadata_commit_stamp stamp);

/* Initialization failure first publishes ROLLING_BACK. Finish only after a
 * successful decommit established an inaccessible, fresh-on-recommit unit. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_commit_result
nalloc_metadata_commit_begin_rollback(nalloc_metadata_commit_record *record,
                                      nalloc_metadata_commit_stamp stamp);
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_commit_result
nalloc_metadata_commit_finish_rollback(nalloc_metadata_commit_record *record,
                                       nalloc_metadata_commit_stamp stamp);

/* A failed or otherwise uncertain VM transition is never retried normally.
 * Heap teardown owns any recovery from QUARANTINED. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_commit_result
nalloc_metadata_commit_quarantine(nalloc_metadata_commit_record *record,
                                  nalloc_metadata_commit_stamp stamp,
                                  nalloc_metadata_commit_state expected_state);

/* Recovery requires external proof that the old stable owner is abandoned and
 * that repeating same-range commit plus initialization is safe and idempotent.
 * The commit record alone deliberately cannot grant that policy decision. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_commit_try_result
nalloc_metadata_commit_try_recover(
    nalloc_metadata_commit_record *record,
    nalloc_metadata_commit_stamp stalled_stamp, nalloc_owner_token new_owner,
    nalloc_metadata_commit_stamp *recovery_stamp);

/* One acquire load produces a coherent observation and observes metadata
 * initialized before a COMMITTED publication. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_metadata_commit_snapshot_read(
    const nalloc_metadata_commit_record *record,
    nalloc_metadata_commit_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_metadata_commit_is_canonical(
    const nalloc_metadata_commit_record *record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
