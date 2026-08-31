#ifndef NALLOC_INTERNAL_OWNER_REGISTRY_H
#define NALLOC_INTERNAL_OWNER_REGISTRY_H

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

#define NALLOC_OWNER_REGISTRY_RECORD_BYTES NALLOC_CACHE_LINE_BYTES
#define NALLOC_OWNER_REGISTRY_SLOT_BITS UINT32_C(12)
#define NALLOC_OWNER_REGISTRY_TOKEN_SLOT_MASK UINT32_C(0x0fff)
#define NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX UINT16_C(4095)
#define NALLOC_OWNER_REGISTRY_GENERATION_MAX UINT32_C(0xfffff)

typedef uint8_t nalloc_owner_registry_state;

#define NALLOC_OWNER_REGISTRY_UNINITIALIZED UINT8_C(0)
#define NALLOC_OWNER_REGISTRY_INITIALIZING UINT8_C(1)
#define NALLOC_OWNER_REGISTRY_ACTIVE UINT8_C(2)
#define NALLOC_OWNER_REGISTRY_ABANDONED UINT8_C(3)
#define NALLOC_OWNER_REGISTRY_ADOPTING UINT8_C(4)
#define NALLOC_OWNER_REGISTRY_CLOSING UINT8_C(5)
#define NALLOC_OWNER_REGISTRY_AVAILABLE UINT8_C(6)
#define NALLOC_OWNER_REGISTRY_QUARANTINED UINT8_C(7)

typedef uint8_t nalloc_owner_registry_result;

#define NALLOC_OWNER_REGISTRY_OK UINT8_C(0)
#define NALLOC_OWNER_REGISTRY_INVALID UINT8_C(1)
#define NALLOC_OWNER_REGISTRY_STATE_MISMATCH UINT8_C(2)
#define NALLOC_OWNER_REGISTRY_GENERATION_EXHAUSTED UINT8_C(3)

typedef struct {
  uint64_t raw;
  nalloc_owner_token token;
  nalloc_owner_registry_state state;
} nalloc_owner_registry_snapshot;

/* Requires a valid owner token from an established owner epoch. */
static inline uint16_t
nalloc_owner_registry_token_slot(nalloc_owner_token token) {
  return (uint16_t)(token.value & NALLOC_OWNER_REGISTRY_TOKEN_SLOT_MASK);
}

#if defined(__cplusplus)
typedef struct nalloc_owner_registry_record nalloc_owner_registry_record;
static_assert(NALLOC_OWNER_REGISTRY_TOKEN_SLOT_MASK ==
              ((UINT32_C(1) << NALLOC_OWNER_REGISTRY_SLOT_BITS) - UINT32_C(1)));
#else
typedef _Atomic uint64_t nalloc_owner_registry_atomic_word;

typedef struct nalloc_owner_registry_record {
  NALLOC_ALIGNAS(64) nalloc_owner_registry_atomic_word control;
  nalloc_owner_registry_atomic_word maintenance_page_limit;
  nalloc_owner_registry_atomic_word maintenance_report;
  uint8_t padding[40];
} nalloc_owner_registry_record;

_Static_assert(sizeof(nalloc_owner_registry_record) ==
                   NALLOC_OWNER_REGISTRY_RECORD_BYTES,
               "owner registry records must occupy one cache line");
_Static_assert(_Alignof(nalloc_owner_registry_record) ==
                   NALLOC_CACHE_LINE_BYTES,
               "owner registry records must be cache-line isolated");
_Static_assert(offsetof(nalloc_owner_registry_record, maintenance_page_limit) ==
                   sizeof(nalloc_owner_registry_atomic_word),
               "maintenance page limit follows registry control");
_Static_assert(offsetof(nalloc_owner_registry_record, maintenance_report) ==
                   sizeof(nalloc_owner_registry_atomic_word) * 2U,
               "maintenance report follows its page limit");
_Static_assert(offsetof(nalloc_owner_registry_record, padding) ==
                   sizeof(nalloc_owner_registry_atomic_word) * 3U,
               "registry padding preserves the cold-line layout");
_Static_assert(NALLOC_OWNER_REGISTRY_TOKEN_SLOT_MASK ==
                   ((UINT32_C(1) << NALLOC_OWNER_REGISTRY_SLOT_BITS) -
                    UINT32_C(1)),
               "owner-token slot mask follows its packed bit width");
#endif

bool nalloc_owner_registry_token_make(uint16_t slot, uint32_t generation,
                                      nalloc_owner_token *token);
bool nalloc_owner_registry_token_decode(nalloc_owner_token token,
                                        uint16_t *slot, uint32_t *generation);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_owner_registry_initialize(nalloc_owner_registry_record *record);
bool nalloc_owner_registry_atomics_are_lock_free(
    const nalloc_owner_registry_record *record);
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_record *
nalloc_owner_registry_record_for_token(nalloc_owner_registry_record *records,
                                       uint16_t record_count,
                                       nalloc_owner_token token);

NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_result
nalloc_owner_registry_activate(nalloc_owner_registry_record *record,
                               uint16_t slot, nalloc_owner_token *token);
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_result
nalloc_owner_registry_abandon(nalloc_owner_registry_record *record,
                              nalloc_owner_token token);
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_result
nalloc_owner_registry_begin_adoption(nalloc_owner_registry_record *record,
                                     nalloc_owner_token token);
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_result
nalloc_owner_registry_publish_adopted(nalloc_owner_registry_record *record,
                                      nalloc_owner_token token);
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_result
nalloc_owner_registry_restore_abandoned(nalloc_owner_registry_record *record,
                                        nalloc_owner_token token);
/* An active owner that detects unrecoverable external state prevents lifetime
 * reuse with one exact state transition. */
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_result
nalloc_owner_registry_quarantine_active(nalloc_owner_registry_record *record,
                                        nalloc_owner_token token);

/* The caller has independently proved that no live external allocation state
 * remains for this token. */
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_result
nalloc_owner_registry_begin_close(nalloc_owner_registry_record *record,
                                  nalloc_owner_token token,
                                  nalloc_owner_registry_state expected_state);
NALLOC_NOINLINE NALLOC_COLD nalloc_owner_registry_result
nalloc_owner_registry_finish_close(nalloc_owner_registry_record *record,
                                   nalloc_owner_token token);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_owner_registry_snapshot_read(const nalloc_owner_registry_record *record,
                                    nalloc_owner_registry_snapshot *snapshot);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_owner_registry_is_canonical(const nalloc_owner_registry_record *record);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
