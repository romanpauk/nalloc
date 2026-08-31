#ifndef NALLOC_INTERNAL_LARGE_HEAD_H
#define NALLOC_INTERNAL_LARGE_HEAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus)
#include <stdatomic.h>
#endif

#include "nalloc/internal/base.h"
#include "nalloc/internal/large_zone.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_LARGE_HEAD_RECORD_BYTES ((size_t)UINT32_C(32))
#define NALLOC_LARGE_HEAD_GENERATION_MAX UINT32_MAX
#define NALLOC_LARGE_HEAD_COMMITTED_PAGE_MAX                                   \
  (NALLOC_LARGE_ZONE_MAX_BYTES / NALLOC_LARGE_ZONE_PAGE_BYTES)
#define NALLOC_LARGE_HEAD_COMMITTED_PAGE_SHIFT UINT32_C(35)
#define NALLOC_LARGE_HEAD_COMMITTED_PAGE_BITS UINT32_C(19)
#define NALLOC_LARGE_HEAD_NUMA_NODE_INVALID UINT16_MAX

#define NALLOC_LARGE_HEAD_FLAG_COMMITTED UINT8_C(1)
#define NALLOC_LARGE_HEAD_FLAG_ZEROED UINT8_C(2)
#define NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED UINT8_C(4)
#define NALLOC_LARGE_HEAD_FLAG_MASK                                            \
  (NALLOC_LARGE_HEAD_FLAG_COMMITTED | NALLOC_LARGE_HEAD_FLAG_ZEROED |          \
   NALLOC_LARGE_HEAD_FLAG_HUGE_PREFERRED)

typedef uint8_t nalloc_large_head_state;

#define NALLOC_LARGE_HEAD_UNINITIALIZED UINT8_C(0)
#define NALLOC_LARGE_HEAD_AVAILABLE UINT8_C(1)
#define NALLOC_LARGE_HEAD_INITIALIZING UINT8_C(2)
#define NALLOC_LARGE_HEAD_LIVE UINT8_C(3)
#define NALLOC_LARGE_HEAD_RETIRING UINT8_C(4)
#define NALLOC_LARGE_HEAD_QUARANTINED UINT8_C(5)
#define NALLOC_LARGE_HEAD_OWNED UINT8_C(6)

typedef uint8_t nalloc_large_head_result;

#define NALLOC_LARGE_HEAD_OK UINT8_C(0)
#define NALLOC_LARGE_HEAD_INVALID UINT8_C(1)
#define NALLOC_LARGE_HEAD_STATE_MISMATCH UINT8_C(2)
#define NALLOC_LARGE_HEAD_GENERATION_EXHAUSTED UINT8_C(3)

typedef struct {
  uint32_t committed_pages;
  uint16_t numa_node;
  uint8_t flags;
  uint8_t reserved;
} nalloc_large_head_physical;

typedef struct {
  uint32_t requested_size;
  uint32_t committed_pages;
  uint16_t numa_node;
  uint8_t alignment_shift;
  nalloc_large_zone_id zone;
  uint8_t flags;
  uint8_t reserved[3];
} nalloc_large_head_fields;

typedef struct {
  uint32_t generation;
  nalloc_large_zone_id zone;
  uint8_t reserved[3];
} nalloc_large_head_stamp;

typedef struct {
  uint64_t raw;
  uint32_t generation;
  nalloc_large_head_state state;
  uint8_t reserved[3];
} nalloc_large_head_snapshot;

/* The acquire-published head word carries the committed-prefix count. This
 * accessor is valid only for a canonical snapshot returned by snapshot_read. */
static inline uint32_t nalloc_large_head_snapshot_committed_pages(
    nalloc_large_head_snapshot snapshot) {
  return (uint32_t)(snapshot.raw >> NALLOC_LARGE_HEAD_COMMITTED_PAGE_SHIFT) &
         ((UINT32_C(1) << NALLOC_LARGE_HEAD_COMMITTED_PAGE_BITS) - UINT32_C(1));
}

typedef struct {
  nalloc_owner_token owner;
  nalloc_page_id control;
  uint32_t committed_pages;
  uint16_t numa_node;
  nalloc_large_zone_id zone;
  uint8_t flags;
} nalloc_large_head_owned_fields;

#if defined(__cplusplus)
typedef struct nalloc_large_head_record nalloc_large_head_record;
#else
typedef _Atomic uint64_t nalloc_large_head_atomic_word;

typedef struct nalloc_large_head_record {
  NALLOC_ALIGNAS(8) nalloc_large_head_atomic_word word;
  uint32_t requested_size;
  uint32_t committed_pages;
  uint16_t numa_node;
  uint8_t alignment_shift;
  nalloc_large_zone_id zone;
  uint8_t flags;
  uint8_t reserved[11];
} nalloc_large_head_record;

_Static_assert(sizeof(nalloc_large_head_record) ==
                   NALLOC_LARGE_HEAD_RECORD_BYTES,
               "large-head records must remain 32 bytes");
_Static_assert(_Alignof(nalloc_large_head_record) == sizeof(uint64_t),
               "large-head records must remain densely arrayable");
_Static_assert(sizeof(nalloc_large_head_atomic_word) == sizeof(uint64_t),
               "large-head atomic words must remain compact");
#endif

#if defined(__cplusplus)
static_assert(sizeof(nalloc_large_head_physical) == 8U);
static_assert(sizeof(nalloc_large_head_fields) == 16U);
static_assert(sizeof(nalloc_large_head_stamp) == 8U);
static_assert(sizeof(nalloc_large_head_snapshot) == 16U);
static_assert(sizeof(nalloc_large_head_owned_fields) == 16U);
#else
_Static_assert(sizeof(nalloc_large_head_physical) == 8U,
               "large physical state must remain compact");
_Static_assert(sizeof(nalloc_large_head_fields) == 16U,
               "large live fields must remain compact");
_Static_assert(sizeof(nalloc_large_head_stamp) == 8U,
               "large lifetime stamps must remain compact");
_Static_assert(sizeof(nalloc_large_head_snapshot) == 16U,
               "large snapshots must remain compact");
_Static_assert(sizeof(nalloc_large_head_owned_fields) == 16U,
               "owned markers reuse existing large-head fields");
#endif

/* Initialization is exclusive over a newly committed metadata unit. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_head_initialize(nalloc_large_head_record *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_head_array_initialize(nalloc_large_head_record *records,
                                   size_t record_count);
bool nalloc_large_head_atomic_is_lock_free(
    const nalloc_large_head_record *record);

/* The extent claimant acquire-claims an unused head. Prior retained physical
 * state is returned only on success and remains stable through INITIALIZING. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_head_result
nalloc_large_head_begin_activate(nalloc_large_head_record *record,
                                 nalloc_large_zone_id zone,
                                 nalloc_large_head_physical *prior,
                                 nalloc_large_head_stamp *stamp);

/* Publish follows successful payload preparation and descriptor publication.
 * Exact rollback instead republishes caller-supplied physical state. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_head_result
nalloc_large_head_publish_live(nalloc_large_head_record *record,
                               nalloc_large_head_stamp stamp,
                               nalloc_large_head_fields fields);
NALLOC_NOINLINE NALLOC_COLD nalloc_large_head_result
nalloc_large_head_abort_activate(nalloc_large_head_record *record,
                                 nalloc_large_head_stamp stamp,
                                 nalloc_large_head_physical physical);
NALLOC_NOINLINE NALLOC_COLD nalloc_large_head_result
nalloc_large_head_publish_owned(nalloc_large_head_record *record,
                                nalloc_large_head_stamp stamp,
                                nalloc_large_head_owned_fields fields);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_large_head_owned_fields_read(
    const nalloc_large_head_record *record,
    nalloc_large_head_snapshot expected_snapshot,
    nalloc_large_head_owned_fields *fields);
NALLOC_NOINLINE NALLOC_COLD nalloc_large_head_result
nalloc_large_head_begin_retire_owned(nalloc_large_head_record *record,
                                     nalloc_large_head_owned_fields *fields,
                                     nalloc_large_head_stamp *stamp);

/* Exactly one free acquire-claims LIVE. It receives immutable fields only
 * after winning RETIRING, so losing frees never race later field reuse. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_head_result
nalloc_large_head_begin_retire(nalloc_large_head_record *record,
                               nalloc_large_head_fields *fields,
                               nalloc_large_head_stamp *stamp);

/* Descriptor retirement precedes the extent's release publication. The head
 * may remain RETIRING through that publication; AVAILABLE then exposes the
 * retained physical state to a later successful claimant. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_head_result
nalloc_large_head_finish_retire(nalloc_large_head_record *record,
                                nalloc_large_head_stamp stamp,
                                nalloc_large_head_physical physical);

/* Uncertain VM or metadata work terminally owns this exact extent lifetime.
 * AVAILABLE is accepted only after a preceding pool-release failure. */
NALLOC_NOINLINE NALLOC_COLD nalloc_large_head_result
nalloc_large_head_quarantine(nalloc_large_head_record *record,
                             nalloc_large_head_stamp stamp,
                             nalloc_large_head_state expected_state);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_head_snapshot_read(const nalloc_large_head_record *record,
                                nalloc_large_head_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_head_fields_read(const nalloc_large_head_record *record,
                              nalloc_large_head_snapshot expected_snapshot,
                              nalloc_large_head_fields *fields);
/* AVAILABLE retains only physical-prefix state. Exact inspection requires
 * external quiescence, matching the complete canonical-inspection contract. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_head_physical_read(const nalloc_large_head_record *record,
                                nalloc_large_head_snapshot expected_snapshot,
                                nalloc_large_head_physical *physical);
/* Complete canonical inspection requires external quiescence. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_large_head_is_canonical(const nalloc_large_head_record *record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
