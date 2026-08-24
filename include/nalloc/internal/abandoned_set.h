#ifndef NALLOC_INTERNAL_ABANDONED_SET_H
#define NALLOC_INTERNAL_ABANDONED_SET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__cplusplus)
#include <stdatomic.h>
#endif

#include "nalloc/internal/base.h"
#include "nalloc/internal/owner_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_ABANDONED_SET_GROUP_BITS UINT16_C(64)
#define NALLOC_ABANDONED_SET_GROUP_COUNT UINT8_C(64)
#define NALLOC_ABANDONED_SET_RECORD_BYTES ((size_t)UINT16_C(512))

typedef uint8_t nalloc_abandoned_set_result;

#define NALLOC_ABANDONED_SET_OK UINT8_C(0)
#define NALLOC_ABANDONED_SET_NONE UINT8_C(1)
#define NALLOC_ABANDONED_SET_INVALID UINT8_C(2)
#define NALLOC_ABANDONED_SET_STATE_MISMATCH UINT8_C(3)

#if defined(__cplusplus)
typedef struct nalloc_abandoned_set nalloc_abandoned_set;
#else
typedef _Atomic uint64_t nalloc_abandoned_set_atomic_word;

typedef struct nalloc_abandoned_set {
  NALLOC_ALIGNAS(64)
  nalloc_abandoned_set_atomic_word groups[NALLOC_ABANDONED_SET_GROUP_COUNT];
} nalloc_abandoned_set;

_Static_assert(sizeof(nalloc_abandoned_set) ==
                   NALLOC_ABANDONED_SET_RECORD_BYTES,
               "abandoned set must remain one 4096-bit plane");
_Static_assert(_Alignof(nalloc_abandoned_set) == NALLOC_CACHE_LINE_BYTES,
               "abandoned set must remain cache-line aligned");
_Static_assert(sizeof(nalloc_abandoned_set_atomic_word) == sizeof(uint64_t),
               "abandoned-set atomic words must remain compact");
#endif

/* Initialization is single-threaded over permanent node metadata. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_abandoned_set_initialize(nalloc_abandoned_set *set);
bool nalloc_abandoned_set_atomics_are_lock_free(
    const nalloc_abandoned_set *set);

/* ABANDONED registry state is authoritative. Publication is an idempotent
 * release signal for the token's slot and remains safe across stale bits. The
 * range form maps global tokens onto a contiguous node-local record range. */
NALLOC_NOINLINE NALLOC_COLD nalloc_abandoned_set_result
nalloc_abandoned_set_publish(nalloc_abandoned_set *set,
                             nalloc_owner_registry_record *records,
                             uint16_t record_count, nalloc_owner_token token);
NALLOC_NOINLINE NALLOC_COLD nalloc_abandoned_set_result
nalloc_abandoned_set_publish_range(nalloc_abandoned_set *set,
                                   nalloc_owner_registry_record *records,
                                   uint16_t first_slot, uint16_t record_count,
                                   nalloc_owner_token token);

/* Search begins at a group and examines at most group_budget groups. Signaled
 * slots are attempted first; the same registry range is then scanned directly
 * so an owner paused before signaling cannot hide ABANDONED state. Exactly one
 * caller can publish the returned token as ADOPTING. Output is unchanged for
 * NONE or errors. The range form preserves global token slots while indexing
 * records and abandoned bits locally from first_slot. */
NALLOC_NOINLINE NALLOC_COLD nalloc_abandoned_set_result
nalloc_abandoned_set_try_adopt(nalloc_abandoned_set *set,
                               nalloc_owner_registry_record *records,
                               uint16_t record_count, uint8_t start_group,
                               uint8_t group_budget,
                               nalloc_owner_token *adopting_token);
NALLOC_NOINLINE NALLOC_COLD nalloc_abandoned_set_result
nalloc_abandoned_set_try_adopt_range(nalloc_abandoned_set *set,
                                     nalloc_owner_registry_record *records,
                                     uint16_t first_slot, uint16_t record_count,
                                     uint8_t start_group, uint8_t group_budget,
                                     nalloc_owner_token *adopting_token);

/* Concurrent diagnostic count; no exact snapshot is promised. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_abandoned_set_pending_count(const nalloc_abandoned_set *set,
                                   uint16_t record_count,
                                   uint16_t *pending_count);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_abandoned_set_is_canonical(const nalloc_abandoned_set *set,
                                  uint16_t record_count);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
