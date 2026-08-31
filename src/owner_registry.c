#include "nalloc/internal/owner_registry.h"

#include <string.h>

#define NALLOC_OWNER_REGISTRY_STATE_BITS UINT32_C(3)
#define NALLOC_OWNER_REGISTRY_STATE_MASK UINT64_C(0x7)
#define NALLOC_OWNER_REGISTRY_GENERATION_SHIFT NALLOC_OWNER_REGISTRY_STATE_BITS
#define NALLOC_OWNER_REGISTRY_GENERATION_MASK UINT64_C(0xfffff)
#define NALLOC_OWNER_REGISTRY_SLOT_SHIFT UINT32_C(23)
#define NALLOC_OWNER_REGISTRY_SLOT_MASK UINT64_C(0xfff)
#define NALLOC_OWNER_REGISTRY_RESERVED_MASK UINT64_C(0xfffffff800000000)

static uint64_t
nalloc_owner_registry_control_pack(nalloc_owner_registry_state state,
                                   uint16_t slot, uint32_t generation) {
  return (uint64_t)state |
         ((uint64_t)generation << NALLOC_OWNER_REGISTRY_GENERATION_SHIFT) |
         ((uint64_t)slot << NALLOC_OWNER_REGISTRY_SLOT_SHIFT);
}

static nalloc_owner_registry_snapshot
nalloc_owner_registry_control_unpack(uint64_t raw) {
  const uint16_t slot = (uint16_t)((raw >> NALLOC_OWNER_REGISTRY_SLOT_SHIFT) &
                                   NALLOC_OWNER_REGISTRY_SLOT_MASK);
  const uint32_t generation =
      (uint32_t)((raw >> NALLOC_OWNER_REGISTRY_GENERATION_SHIFT) &
                 NALLOC_OWNER_REGISTRY_GENERATION_MASK);
  nalloc_owner_token token = nalloc_owner_token_invalid();
  (void)nalloc_owner_registry_token_make(slot, generation, &token);
  return (nalloc_owner_registry_snapshot){
      .raw = raw,
      .token = token,
      .state =
          (nalloc_owner_registry_state)(raw & NALLOC_OWNER_REGISTRY_STATE_MASK),
  };
}

static bool nalloc_owner_registry_snapshot_is_canonical(
    nalloc_owner_registry_snapshot snapshot) {
  if ((snapshot.raw & NALLOC_OWNER_REGISTRY_RESERVED_MASK) != 0U) {
    return false;
  }
  switch (snapshot.state) {
  case NALLOC_OWNER_REGISTRY_UNINITIALIZED:
    return snapshot.raw == 0U;
  case NALLOC_OWNER_REGISTRY_INITIALIZING:
  case NALLOC_OWNER_REGISTRY_ACTIVE:
  case NALLOC_OWNER_REGISTRY_ABANDONED:
  case NALLOC_OWNER_REGISTRY_ADOPTING:
  case NALLOC_OWNER_REGISTRY_CLOSING:
  case NALLOC_OWNER_REGISTRY_AVAILABLE:
  case NALLOC_OWNER_REGISTRY_QUARANTINED:
    return nalloc_owner_token_is_valid(snapshot.token);
  default:
    return false;
  }
}

static bool
nalloc_owner_registry_matches_token(nalloc_owner_registry_snapshot snapshot,
                                    nalloc_owner_token token) {
  return nalloc_owner_registry_snapshot_is_canonical(snapshot) &&
         nalloc_owner_token_equal(snapshot.token, token);
}

static nalloc_owner_registry_result
nalloc_owner_registry_classify_actual(uint64_t raw) {
  return nalloc_owner_registry_snapshot_is_canonical(
             nalloc_owner_registry_control_unpack(raw))
             ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
             : NALLOC_OWNER_REGISTRY_INVALID;
}

bool nalloc_owner_registry_token_make(uint16_t slot, uint32_t generation,
                                      nalloc_owner_token *token) {
  if (token == NULL || slot >= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      generation == 0U || generation > NALLOC_OWNER_REGISTRY_GENERATION_MAX) {
    return false;
  }
  *token = nalloc_owner_token_make(
      (generation << NALLOC_OWNER_REGISTRY_SLOT_BITS) | (uint32_t)slot);
  return true;
}

bool nalloc_owner_registry_token_decode(nalloc_owner_token token,
                                        uint16_t *slot, uint32_t *generation) {
  if (slot == NULL || generation == NULL ||
      !nalloc_owner_token_is_valid(token)) {
    return false;
  }
  const uint16_t decoded_slot = nalloc_owner_registry_token_slot(token);
  const uint32_t decoded_generation =
      token.value >> NALLOC_OWNER_REGISTRY_SLOT_BITS;
  if (decoded_slot >= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      decoded_generation == 0U ||
      decoded_generation > NALLOC_OWNER_REGISTRY_GENERATION_MAX) {
    return false;
  }
  *slot = decoded_slot;
  *generation = decoded_generation;
  return true;
}

bool nalloc_owner_registry_initialize(nalloc_owner_registry_record *record) {
  if (record == NULL) {
    return false;
  }
  atomic_init(&record->control, UINT64_C(0));
  atomic_init(&record->maintenance_page_limit, UINT64_C(0));
  atomic_init(&record->maintenance_report, UINT64_C(0));
  (void)memset(record->padding, 0, sizeof(record->padding));
  return true;
}

bool nalloc_owner_registry_atomics_are_lock_free(
    const nalloc_owner_registry_record *record) {
  return record != NULL && atomic_is_lock_free(&record->control) &&
         atomic_is_lock_free(&record->maintenance_page_limit) &&
         atomic_is_lock_free(&record->maintenance_report);
}

nalloc_owner_registry_record *
nalloc_owner_registry_record_for_token(nalloc_owner_registry_record *records,
                                       uint16_t record_count,
                                       nalloc_owner_token token) {
  uint16_t slot = 0U;
  uint32_t generation = 0U;
  if (records == NULL || record_count == 0U ||
      !nalloc_owner_registry_token_decode(token, &slot, &generation) ||
      slot >= record_count) {
    return NULL;
  }
  (void)generation;
  return &records[slot];
}

nalloc_owner_registry_result
nalloc_owner_registry_activate(nalloc_owner_registry_record *record,
                               uint16_t slot, nalloc_owner_token *token) {
  if (record == NULL || token == NULL ||
      slot >= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  const uint64_t current =
      atomic_load_explicit(&record->control, memory_order_acquire);
  const nalloc_owner_registry_snapshot snapshot =
      nalloc_owner_registry_control_unpack(current);
  if (!nalloc_owner_registry_snapshot_is_canonical(snapshot) ||
      (snapshot.state != NALLOC_OWNER_REGISTRY_UNINITIALIZED &&
       snapshot.state != NALLOC_OWNER_REGISTRY_AVAILABLE)) {
    return nalloc_owner_registry_snapshot_is_canonical(snapshot)
               ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
               : NALLOC_OWNER_REGISTRY_INVALID;
  }
  uint16_t previous_slot = slot;
  uint32_t previous_generation = 0U;
  if (snapshot.state == NALLOC_OWNER_REGISTRY_AVAILABLE &&
      (!nalloc_owner_registry_token_decode(snapshot.token, &previous_slot,
                                           &previous_generation) ||
       previous_slot != slot)) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  if (previous_generation == NALLOC_OWNER_REGISTRY_GENERATION_MAX) {
    const uint64_t quarantined = nalloc_owner_registry_control_pack(
        NALLOC_OWNER_REGISTRY_QUARANTINED, slot, previous_generation);
    uint64_t expected = current;
    if (atomic_compare_exchange_strong_explicit(
            &record->control, &expected, quarantined, memory_order_acq_rel,
            memory_order_acquire)) {
      return NALLOC_OWNER_REGISTRY_GENERATION_EXHAUSTED;
    }
    return nalloc_owner_registry_classify_actual(expected);
  }
  const uint32_t generation = previous_generation + UINT32_C(1);
  nalloc_owner_token next_token;
  if (!nalloc_owner_registry_token_make(slot, generation, &next_token)) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  const uint64_t initializing = nalloc_owner_registry_control_pack(
      NALLOC_OWNER_REGISTRY_INITIALIZING, slot, generation);
  uint64_t expected = current;
  if (!atomic_compare_exchange_strong_explicit(
          &record->control, &expected, initializing, memory_order_acq_rel,
          memory_order_acquire)) {
    return nalloc_owner_registry_classify_actual(expected);
  }

  atomic_store_explicit(&record->maintenance_page_limit, UINT64_C(0),
                        memory_order_relaxed);
  atomic_store_explicit(&record->maintenance_report, UINT64_C(0),
                        memory_order_relaxed);
  (void)memset(record->padding, 0, sizeof(record->padding));

  expected = initializing;
  const uint64_t active = nalloc_owner_registry_control_pack(
      NALLOC_OWNER_REGISTRY_ACTIVE, slot, generation);
  if (!atomic_compare_exchange_strong_explicit(&record->control, &expected,
                                               active, memory_order_release,
                                               memory_order_relaxed)) {
    return nalloc_owner_registry_classify_actual(expected);
  }
  *token = next_token;
  return NALLOC_OWNER_REGISTRY_OK;
}

// Lifecycle dimensions deliberately retain their compact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_owner_registry_result nalloc_owner_registry_transition(
    nalloc_owner_registry_record *record, nalloc_owner_token token,
    nalloc_owner_registry_state expected_state,
    nalloc_owner_registry_state desired_state, memory_order success_order) {
  if (record == NULL) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  const uint64_t current =
      atomic_load_explicit(&record->control, memory_order_acquire);
  const nalloc_owner_registry_snapshot snapshot =
      nalloc_owner_registry_control_unpack(current);
  if (!nalloc_owner_registry_matches_token(snapshot, token) ||
      snapshot.state != expected_state) {
    return nalloc_owner_registry_snapshot_is_canonical(snapshot)
               ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
               : NALLOC_OWNER_REGISTRY_INVALID;
  }
  const uint64_t desired =
      (current & ~NALLOC_OWNER_REGISTRY_STATE_MASK) | (uint64_t)desired_state;
  uint64_t expected = current;
  const memory_order failure_order = success_order == memory_order_acq_rel
                                         ? memory_order_acquire
                                         : memory_order_relaxed;
  if (atomic_compare_exchange_strong_explicit(
          &record->control, &expected, desired, success_order, failure_order)) {
    return NALLOC_OWNER_REGISTRY_OK;
  }
  return nalloc_owner_registry_classify_actual(expected);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_owner_registry_result
nalloc_owner_registry_abandon(nalloc_owner_registry_record *record,
                              nalloc_owner_token token) {
  return nalloc_owner_registry_transition(
      record, token, NALLOC_OWNER_REGISTRY_ACTIVE,
      NALLOC_OWNER_REGISTRY_ABANDONED, memory_order_release);
}

nalloc_owner_registry_result
nalloc_owner_registry_begin_adoption(nalloc_owner_registry_record *record,
                                     nalloc_owner_token token) {
  return nalloc_owner_registry_transition(
      record, token, NALLOC_OWNER_REGISTRY_ABANDONED,
      NALLOC_OWNER_REGISTRY_ADOPTING, memory_order_acq_rel);
}

nalloc_owner_registry_result
nalloc_owner_registry_publish_adopted(nalloc_owner_registry_record *record,
                                      nalloc_owner_token token) {
  return nalloc_owner_registry_transition(
      record, token, NALLOC_OWNER_REGISTRY_ADOPTING,
      NALLOC_OWNER_REGISTRY_ACTIVE, memory_order_release);
}

nalloc_owner_registry_result
nalloc_owner_registry_restore_abandoned(nalloc_owner_registry_record *record,
                                        nalloc_owner_token token) {
  return nalloc_owner_registry_transition(
      record, token, NALLOC_OWNER_REGISTRY_ADOPTING,
      NALLOC_OWNER_REGISTRY_ABANDONED, memory_order_release);
}

nalloc_owner_registry_result
nalloc_owner_registry_quarantine_active(nalloc_owner_registry_record *record,
                                        nalloc_owner_token token) {
  return nalloc_owner_registry_transition(
      record, token, NALLOC_OWNER_REGISTRY_ACTIVE,
      NALLOC_OWNER_REGISTRY_QUARANTINED, memory_order_release);
}

nalloc_owner_registry_result
nalloc_owner_registry_begin_close(nalloc_owner_registry_record *record,
                                  nalloc_owner_token token,
                                  nalloc_owner_registry_state expected_state) {
  if (expected_state != NALLOC_OWNER_REGISTRY_ACTIVE &&
      expected_state != NALLOC_OWNER_REGISTRY_ABANDONED) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  return nalloc_owner_registry_transition(record, token, expected_state,
                                          NALLOC_OWNER_REGISTRY_CLOSING,
                                          memory_order_acq_rel);
}

nalloc_owner_registry_result
nalloc_owner_registry_finish_close(nalloc_owner_registry_record *record,
                                   nalloc_owner_token token) {
  if (record == NULL) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  const uint64_t current =
      atomic_load_explicit(&record->control, memory_order_acquire);
  const nalloc_owner_registry_snapshot snapshot =
      nalloc_owner_registry_control_unpack(current);
  if (!nalloc_owner_registry_matches_token(snapshot, token) ||
      snapshot.state != NALLOC_OWNER_REGISTRY_CLOSING) {
    return nalloc_owner_registry_snapshot_is_canonical(snapshot)
               ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
               : NALLOC_OWNER_REGISTRY_INVALID;
  }
  const uint64_t available = (current & ~NALLOC_OWNER_REGISTRY_STATE_MASK) |
                             (uint64_t)NALLOC_OWNER_REGISTRY_AVAILABLE;
  uint64_t expected = current;
  if (atomic_compare_exchange_strong_explicit(&record->control, &expected,
                                              available, memory_order_release,
                                              memory_order_relaxed)) {
    return NALLOC_OWNER_REGISTRY_OK;
  }
  return nalloc_owner_registry_classify_actual(expected);
}

bool nalloc_owner_registry_snapshot_read(
    const nalloc_owner_registry_record *record,
    nalloc_owner_registry_snapshot *snapshot) {
  if (record == NULL || snapshot == NULL) {
    return false;
  }
  const uint64_t raw =
      atomic_load_explicit(&record->control, memory_order_acquire);
  const nalloc_owner_registry_snapshot decoded =
      nalloc_owner_registry_control_unpack(raw);
  if (!nalloc_owner_registry_snapshot_is_canonical(decoded)) {
    return false;
  }
  *snapshot = decoded;
  return true;
}

bool nalloc_owner_registry_is_canonical(
    const nalloc_owner_registry_record *record) {
  nalloc_owner_registry_snapshot snapshot;
  if (!nalloc_owner_registry_snapshot_read(record, &snapshot)) {
    return false;
  }
  if (snapshot.state == NALLOC_OWNER_REGISTRY_INITIALIZING) {
    return true;
  }
  for (size_t index = 0U; index < sizeof(record->padding); ++index) {
    if (record->padding[index] != 0U) {
      return false;
    }
  }
  return true;
}
