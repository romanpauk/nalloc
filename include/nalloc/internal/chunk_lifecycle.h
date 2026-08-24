#ifndef NALLOC_INTERNAL_CHUNK_LIFECYCLE_H
#define NALLOC_INTERNAL_CHUNK_LIFECYCLE_H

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

typedef uint8_t nalloc_chunk_lifecycle_state;

#define NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED UINT8_C(0)
#define NALLOC_CHUNK_LIFECYCLE_INITIALIZING UINT8_C(1)
#define NALLOC_CHUNK_LIFECYCLE_OWNED UINT8_C(2)
#define NALLOC_CHUNK_LIFECYCLE_RETIRING UINT8_C(3)
#define NALLOC_CHUNK_LIFECYCLE_AVAILABLE UINT8_C(4)
#define NALLOC_CHUNK_LIFECYCLE_ABANDONED UINT8_C(5)
#define NALLOC_CHUNK_LIFECYCLE_ADOPTING UINT8_C(6)
#define NALLOC_CHUNK_LIFECYCLE_QUARANTINED UINT8_C(7)

typedef uint8_t nalloc_chunk_lifecycle_result;

#define NALLOC_CHUNK_LIFECYCLE_OK UINT8_C(0)
#define NALLOC_CHUNK_LIFECYCLE_INVALID UINT8_C(1)
#define NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH UINT8_C(2)
#define NALLOC_CHUNK_LIFECYCLE_GENERATION_EXHAUSTED UINT8_C(3)

#define NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX UINT32_C(0x1fffffff)
#define NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES ((size_t)UINT32_C(8))

#if defined(__cplusplus)
typedef struct nalloc_chunk_lifecycle_record nalloc_chunk_lifecycle_record;
#else
typedef _Atomic uint64_t nalloc_chunk_lifecycle_atomic_word;

typedef struct {
  NALLOC_ALIGNAS(8) nalloc_chunk_lifecycle_atomic_word word;
} nalloc_chunk_lifecycle_record;

_Static_assert(sizeof(nalloc_chunk_lifecycle_record) ==
                   NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES,
               "chunk lifecycle record must remain eight bytes");
_Static_assert(_Alignof(nalloc_chunk_lifecycle_record) == sizeof(uint64_t),
               "chunk lifecycle records must remain densely arrayable");
_Static_assert(sizeof(nalloc_chunk_lifecycle_atomic_word) == sizeof(uint64_t),
               "chunk lifecycle atomics must remain compact");
#endif

typedef struct {
  nalloc_owner_token owner;
  uint32_t generation;
} nalloc_chunk_owner_stamp;

typedef struct {
  uint64_t raw;
  nalloc_owner_token owner;
  uint32_t generation;
  nalloc_chunk_lifecycle_state state;
} nalloc_chunk_lifecycle_snapshot;

/* Initialization is single-threaded. Zero is the canonical uninitialized
 * representation supplied by newly committed metadata pages. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_lifecycle_initialize(nalloc_chunk_lifecycle_record *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_chunk_lifecycle_array_initialize(nalloc_chunk_lifecycle_record *records,
                                        size_t record_count);
bool nalloc_chunk_lifecycle_atomic_is_lock_free(
    const nalloc_chunk_lifecycle_record *record);

/* The caller already owns the corresponding cleared chunk-claim bit. */
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_begin_claimed(nalloc_chunk_lifecycle_record *record,
                                     nalloc_owner_token owner,
                                     nalloc_chunk_owner_stamp *stamp);
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_publish_initialized(
    nalloc_chunk_lifecycle_record *record, nalloc_chunk_owner_stamp stamp);
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_abort_initialization(
    nalloc_chunk_lifecycle_record *record, nalloc_chunk_owner_stamp stamp);

NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_begin_retire(nalloc_chunk_lifecycle_record *record,
                                    nalloc_chunk_owner_stamp stamp);
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_finish_retire(nalloc_chunk_lifecycle_record *record,
                                     nalloc_chunk_owner_stamp stamp);

/* Registry/queue publication precedes abandonment. Only a caller that has
 * independently verified the old registry entry may begin adoption. */
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_publish_abandoned(nalloc_chunk_lifecycle_record *record,
                                         nalloc_chunk_owner_stamp stamp);
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_begin_adoption(nalloc_chunk_lifecycle_record *record,
                                      nalloc_chunk_owner_stamp abandoned_stamp,
                                      nalloc_owner_token new_owner,
                                      nalloc_chunk_owner_stamp *adopting_stamp);
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_publish_adopted(nalloc_chunk_lifecycle_record *record,
                                       nalloc_chunk_owner_stamp adopting_stamp);
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_restore_abandoned(
    nalloc_chunk_lifecycle_record *record,
    nalloc_chunk_owner_stamp adopting_stamp, nalloc_owner_token old_owner,
    nalloc_chunk_owner_stamp *abandoned_stamp);

/* An uncertain transition is never made available again. There is no normal
 * transition out of QUARANTINED; heap teardown owns recovery. */
NALLOC_NOINLINE NALLOC_COLD nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_quarantine(nalloc_chunk_lifecycle_record *record,
                                  nalloc_chunk_owner_stamp stamp,
                                  nalloc_chunk_lifecycle_state expected_state);

/* One acquire load produces a coherent snapshot. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_chunk_lifecycle_snapshot_read(
    const nalloc_chunk_lifecycle_record *record,
    nalloc_chunk_lifecycle_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_chunk_lifecycle_is_canonical(
    const nalloc_chunk_lifecycle_record *record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
