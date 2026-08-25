#ifndef NALLOC_INTERNAL_RUN_HEAD_H
#define NALLOC_INTERNAL_RUN_HEAD_H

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

#define NALLOC_RUN_HEAD_RECORD_BYTES ((size_t)UINT32_C(32))
#define NALLOC_RUN_HEAD_GENERATION_MAX UINT32_C(0x1fffffff)
#define NALLOC_RUN_HEAD_NUMA_NODE_INVALID UINT16_MAX
#define NALLOC_RUN_HEAD_MIN_PAGES UINT16_C(2)

#define NALLOC_RUN_HEAD_FLAG_COMMITTED UINT8_C(1)
#define NALLOC_RUN_HEAD_FLAG_ZEROED UINT8_C(2)
#define NALLOC_RUN_HEAD_FLAG_MASK                                              \
  (NALLOC_RUN_HEAD_FLAG_COMMITTED | NALLOC_RUN_HEAD_FLAG_ZEROED)

typedef uint8_t nalloc_run_head_state;

#define NALLOC_RUN_HEAD_UNINITIALIZED UINT8_C(0)
#define NALLOC_RUN_HEAD_INITIALIZING UINT8_C(1)
#define NALLOC_RUN_HEAD_LIVE UINT8_C(2)
#define NALLOC_RUN_HEAD_RETURNING UINT8_C(3)
#define NALLOC_RUN_HEAD_RETURNED UINT8_C(4)
#define NALLOC_RUN_HEAD_RETIRING UINT8_C(5)
#define NALLOC_RUN_HEAD_AVAILABLE UINT8_C(6)
#define NALLOC_RUN_HEAD_QUARANTINED UINT8_C(7)

typedef uint8_t nalloc_run_head_result;

#define NALLOC_RUN_HEAD_OK UINT8_C(0)
#define NALLOC_RUN_HEAD_INVALID UINT8_C(1)
#define NALLOC_RUN_HEAD_STATE_MISMATCH UINT8_C(2)
#define NALLOC_RUN_HEAD_GENERATION_EXHAUSTED UINT8_C(3)

typedef struct {
  uint32_t usable_size;
  uint16_t page_count;
  uint16_t returned_offset;
  uint16_t numa_node;
  uint8_t alignment_shift;
  uint8_t flags;
} nalloc_run_head_fields;

typedef struct {
  nalloc_owner_token owner;
  uint32_t generation;
} nalloc_run_head_stamp;

typedef struct {
  uint64_t raw;
  nalloc_owner_token owner;
  uint32_t generation;
  nalloc_run_head_state state;
} nalloc_run_head_snapshot;

#if defined(__cplusplus)
typedef struct nalloc_run_head_record nalloc_run_head_record;
#else
typedef _Atomic uint64_t nalloc_run_head_atomic_word;

typedef struct nalloc_run_head_record {
  NALLOC_ALIGNAS(8) nalloc_run_head_atomic_word word;
  nalloc_page_id next_returned;
  uint32_t usable_size;
  uint16_t page_count;
  uint16_t returned_offset;
  uint16_t numa_node;
  uint8_t alignment_shift;
  uint8_t flags;
  uint64_t reserved;
} nalloc_run_head_record;

_Static_assert(sizeof(nalloc_run_head_record) == NALLOC_RUN_HEAD_RECORD_BYTES,
               "run-head records must remain 32 bytes");
_Static_assert(_Alignof(nalloc_run_head_record) == sizeof(uint64_t),
               "run-head records must remain densely arrayable");
_Static_assert(sizeof(nalloc_run_head_atomic_word) == sizeof(uint64_t),
               "run-head atomic words must remain compact");
#endif

/* Initialization is single-threaded over a newly committed metadata unit. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_run_head_initialize(nalloc_run_head_record *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_run_head_array_initialize(nalloc_run_head_record *records,
                                 size_t record_count);
bool nalloc_run_head_atomic_is_lock_free(const nalloc_run_head_record *record);

/* The owner has already reserved a nonoverlapping span of at least two pages.
 * That minimum keeps simultaneously live 32-byte heads cache-line separated.
 * This transaction claims the record, writes all immutable fields, and
 * release-publishes LIVE.
 */
NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result nalloc_run_head_activate(
    nalloc_run_head_record *record, nalloc_owner_token owner,
    nalloc_run_head_fields fields, nalloc_run_head_stamp *stamp);

/* The stable owner acquire-claims LIVE as transient INITIALIZING before
 * changing an allocation's external shape. A failed begin changes nothing.
 * Finish writes the new fields and release-publishes LIVE; abort republishes
 * the unchanged fields. Remote return never waits for this transaction. */
NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result nalloc_run_head_begin_resize(
    nalloc_run_head_record *record, nalloc_run_head_stamp stamp,
    nalloc_run_head_fields *old_fields);
NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result
nalloc_run_head_finish_resize(nalloc_run_head_record *record,
                              nalloc_run_head_stamp stamp,
                              nalloc_run_head_fields fields);
NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result nalloc_run_head_abort_resize(
    nalloc_run_head_record *record, nalloc_run_head_stamp stamp);

/* Exactly one legitimate free claims LIVE. The winner writes its external
 * compact-ID queue link and publishes RETURNED before publishing the record ID
 * to the future owner-registry MPSC head. */
NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result nalloc_run_head_begin_return(
    nalloc_run_head_record *record, nalloc_run_head_stamp stamp);
NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result
nalloc_run_head_publish_returned(nalloc_run_head_record *record,
                                 nalloc_run_head_stamp stamp,
                                 nalloc_page_id next_returned);

/* The owner uses LIVE for a local free and RETURNED after an acquire queue
 * drain. Descriptor/page cleanup occurs while RETIRING, before finish. */
NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result nalloc_run_head_begin_retire(
    nalloc_run_head_record *record, nalloc_run_head_stamp stamp,
    nalloc_run_head_state expected_state);
NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result
nalloc_run_head_finish_retire(nalloc_run_head_record *record,
                              nalloc_run_head_stamp stamp);

NALLOC_NOINLINE NALLOC_COLD nalloc_run_head_result nalloc_run_head_quarantine(
    nalloc_run_head_record *record, nalloc_run_head_stamp stamp,
    nalloc_run_head_state expected_state);

/* These inspections use acquire loads. Field reads require a stable LIVE,
 * RETURNING, RETURNED, or RETIRING lifetime established by the caller. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_run_head_snapshot_read(const nalloc_run_head_record *record,
                              nalloc_run_head_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_run_head_fields_read(
    const nalloc_run_head_record *record, nalloc_run_head_stamp stamp,
    nalloc_run_head_state expected_state, nalloc_run_head_fields *fields);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_run_head_returned_next_read(const nalloc_run_head_record *record,
                                   nalloc_run_head_stamp stamp,
                                   nalloc_page_id *next_returned);
/* The exclusive return publisher may rewrite its still-private link after a
 * registry-head CAS miss, before its record ID has been published. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_run_head_returned_next_update(nalloc_run_head_record *record,
                                     nalloc_run_head_stamp stamp,
                                     nalloc_page_id next_returned);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_run_head_is_canonical(const nalloc_run_head_record *record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
