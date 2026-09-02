#ifndef NALLOC_INTERNAL_EXTENT_HEAD_H
#define NALLOC_INTERNAL_EXTENT_HEAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus)
#include <stdatomic.h>
#endif

#include "nalloc/internal/base.h"
#include "nalloc/internal/extent_class.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_EXTENT_HEAD_RECORD_BYTES ((size_t)UINT32_C(32))
#define NALLOC_EXTENT_HEAD_GENERATION_MAX UINT32_MAX
#define NALLOC_EXTENT_HEAD_COMMITTED_PAGE_MAX                                  \
  (NALLOC_EXTENT_MAX_BYTES / NALLOC_EXTENT_PAGE_BYTES)
#define NALLOC_EXTENT_HEAD_COMMITTED_PAGE_SHIFT UINT32_C(35)
#define NALLOC_EXTENT_HEAD_COMMITTED_PAGE_BITS UINT32_C(19)
#define NALLOC_EXTENT_HEAD_NUMA_NODE_INVALID UINT16_MAX

#define NALLOC_EXTENT_HEAD_FLAG_COMMITTED UINT8_C(1)
#define NALLOC_EXTENT_HEAD_FLAG_ZEROED UINT8_C(2)
#define NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED UINT8_C(4)
#define NALLOC_EXTENT_HEAD_FLAG_MASK                                           \
  (NALLOC_EXTENT_HEAD_FLAG_COMMITTED | NALLOC_EXTENT_HEAD_FLAG_ZEROED |        \
   NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED)

typedef uint8_t nalloc_extent_head_state;

#define NALLOC_EXTENT_HEAD_UNINITIALIZED UINT8_C(0)
#define NALLOC_EXTENT_HEAD_AVAILABLE UINT8_C(1)
#define NALLOC_EXTENT_HEAD_INITIALIZING UINT8_C(2)
#define NALLOC_EXTENT_HEAD_LIVE UINT8_C(3)
#define NALLOC_EXTENT_HEAD_RETIRING UINT8_C(4)
#define NALLOC_EXTENT_HEAD_QUARANTINED UINT8_C(5)
#define NALLOC_EXTENT_HEAD_OWNED UINT8_C(6)

typedef uint8_t nalloc_extent_head_outcome;

#define NALLOC_EXTENT_HEAD_OK UINT8_C(0)
#define NALLOC_EXTENT_HEAD_INVALID UINT8_C(1)
#define NALLOC_EXTENT_HEAD_STATE_MISMATCH UINT8_C(2)
#define NALLOC_EXTENT_HEAD_GENERATION_EXHAUSTED UINT8_C(3)

typedef struct {
  uint32_t committed_pages;
  uint16_t numa_node;
  uint8_t flags;
  uint8_t reserved;
} nalloc_extent_head_physical;

typedef struct {
  uint32_t requested_size;
  uint32_t committed_pages;
  uint16_t numa_node;
  uint8_t alignment_shift;
  nalloc_extent_class_id extent_class;
  uint8_t flags;
  uint8_t reserved[3];
} nalloc_extent_head_fields;

typedef struct {
  uint32_t generation;
  nalloc_extent_class_id extent_class;
  uint8_t reserved[3];
} nalloc_extent_head_stamp;

typedef struct {
  uint64_t raw;
  uint32_t generation;
  nalloc_extent_head_state state;
  uint8_t reserved[3];
} nalloc_extent_head_snapshot;

/* The acquire-published head word carries the committed-prefix count. This
 * accessor is valid only for a canonical snapshot returned by snapshot_read. */
static inline uint32_t nalloc_extent_head_snapshot_committed_pages(
    nalloc_extent_head_snapshot snapshot) {
  return (uint32_t)(snapshot.raw >> NALLOC_EXTENT_HEAD_COMMITTED_PAGE_SHIFT) &
         ((UINT32_C(1) << NALLOC_EXTENT_HEAD_COMMITTED_PAGE_BITS) -
          UINT32_C(1));
}

typedef struct {
  nalloc_owner_token owner;
  nalloc_page_id control;
  uint32_t committed_pages;
  uint16_t numa_node;
  nalloc_extent_class_id extent_class;
  uint8_t flags;
} nalloc_extent_head_owned_fields;

#if defined(__cplusplus)
typedef struct nalloc_extent_head_record nalloc_extent_head_record;
#else
typedef _Atomic uint64_t nalloc_extent_head_atomic_word;

typedef struct nalloc_extent_head_record {
  NALLOC_ALIGNAS(8) nalloc_extent_head_atomic_word word;
  uint32_t requested_size;
  uint32_t committed_pages;
  uint16_t numa_node;
  uint8_t alignment_shift;
  nalloc_extent_class_id extent_class;
  uint8_t flags;
  uint8_t reserved[11];
} nalloc_extent_head_record;

_Static_assert(sizeof(nalloc_extent_head_record) ==
                   NALLOC_EXTENT_HEAD_RECORD_BYTES,
               "extent-head records must remain 32 bytes");
_Static_assert(_Alignof(nalloc_extent_head_record) == sizeof(uint64_t),
               "extent-head records must remain densely arrayable");
_Static_assert(sizeof(nalloc_extent_head_atomic_word) == sizeof(uint64_t),
               "extent-head atomic words must remain compact");
#endif

#if defined(__cplusplus)
static_assert(sizeof(nalloc_extent_head_physical) == 8U);
static_assert(sizeof(nalloc_extent_head_fields) == 16U);
static_assert(sizeof(nalloc_extent_head_stamp) == 8U);
static_assert(sizeof(nalloc_extent_head_snapshot) == 16U);
static_assert(sizeof(nalloc_extent_head_owned_fields) == 16U);
#else
_Static_assert(sizeof(nalloc_extent_head_physical) == 8U,
               "extent physical fields must remain compact");
_Static_assert(sizeof(nalloc_extent_head_fields) == 16U,
               "extent live fields must remain compact");
_Static_assert(sizeof(nalloc_extent_head_stamp) == 8U,
               "extent lifetime stamps must remain compact");
_Static_assert(sizeof(nalloc_extent_head_snapshot) == 16U,
               "extent snapshots must remain compact");
_Static_assert(sizeof(nalloc_extent_head_owned_fields) == 16U,
               "owned markers reuse existing extent-head fields");
#endif

/* Initialization is exclusive over a newly committed metadata unit. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_head_initialize(nalloc_extent_head_record *record);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_head_array_initialize(nalloc_extent_head_record *records,
                                    size_t record_count);
bool nalloc_extent_head_atomic_is_lock_free(
    const nalloc_extent_head_record *record);

/* The extent claimant acquire-claims an unused head. Prior retained physical
 * state is returned only on success and remains stable through INITIALIZING. */
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_head_outcome nalloc_extent_head_claim(
    nalloc_extent_head_record *record, nalloc_extent_class_id extent_class,
    nalloc_extent_head_physical *prior, nalloc_extent_head_stamp *stamp);

/* Publish follows successful payload preparation and descriptor publication.
 * Exact rollback instead republishes caller-supplied physical state. */
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_head_outcome
nalloc_extent_head_publish_live(nalloc_extent_head_record *record,
                                nalloc_extent_head_stamp stamp,
                                nalloc_extent_head_fields fields);
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_head_outcome
nalloc_extent_head_abort_claim(nalloc_extent_head_record *record,
                               nalloc_extent_head_stamp stamp,
                               nalloc_extent_head_physical physical);
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_head_outcome
nalloc_extent_head_publish_owned(nalloc_extent_head_record *record,
                                 nalloc_extent_head_stamp stamp,
                                 nalloc_extent_head_owned_fields fields);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_extent_head_owned_fields_read(
    const nalloc_extent_head_record *record,
    nalloc_extent_head_snapshot expected_snapshot,
    nalloc_extent_head_owned_fields *fields);
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_head_outcome
nalloc_extent_head_begin_retire_owned(nalloc_extent_head_record *record,
                                      nalloc_extent_head_owned_fields *fields,
                                      nalloc_extent_head_stamp *stamp);

/* Exactly one free acquire-claims LIVE. It receives immutable fields only
 * after winning RETIRING, so losing frees never race later field reuse. */
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_head_outcome
nalloc_extent_head_begin_retire(nalloc_extent_head_record *record,
                                nalloc_extent_head_fields *fields,
                                nalloc_extent_head_stamp *stamp);

/* Descriptor retirement precedes the extent's release publication. The head
 * may remain RETIRING through that publication; AVAILABLE then exposes the
 * retained physical state to a later successful claimant. */
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_head_outcome
nalloc_extent_head_finish_retire(nalloc_extent_head_record *record,
                                 nalloc_extent_head_stamp stamp,
                                 nalloc_extent_head_physical physical);

/* Uncertain VM or metadata work terminally owns this exact extent lifetime.
 * AVAILABLE is accepted only after a preceding pool-release failure. */
NALLOC_NOINLINE NALLOC_COLD nalloc_extent_head_outcome
nalloc_extent_head_quarantine(nalloc_extent_head_record *record,
                              nalloc_extent_head_stamp stamp,
                              nalloc_extent_head_state expected_state);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_head_snapshot_read(const nalloc_extent_head_record *record,
                                 nalloc_extent_head_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_head_fields_read(const nalloc_extent_head_record *record,
                               nalloc_extent_head_snapshot expected_snapshot,
                               nalloc_extent_head_fields *fields);
/* AVAILABLE retains only physical-prefix state. Exact inspection requires
 * external quiescence, matching the complete canonical-inspection contract. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_head_physical_read(const nalloc_extent_head_record *record,
                                 nalloc_extent_head_snapshot expected_snapshot,
                                 nalloc_extent_head_physical *physical);
/* Complete canonical inspection requires external quiescence. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_extent_head_is_canonical(const nalloc_extent_head_record *record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
