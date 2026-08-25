#include "nalloc/internal/owner_registry.h"

#include <string.h>

#define NALLOC_OWNER_REGISTRY_STATE_BITS UINT32_C(3)
#define NALLOC_OWNER_REGISTRY_STATE_MASK UINT64_C(0x7)
#define NALLOC_OWNER_REGISTRY_PUBLISHER_SHIFT NALLOC_OWNER_REGISTRY_STATE_BITS
#define NALLOC_OWNER_REGISTRY_PUBLISHER_MASK UINT64_C(0xfffff)
#define NALLOC_OWNER_REGISTRY_GENERATION_SHIFT UINT32_C(23)
#define NALLOC_OWNER_REGISTRY_GENERATION_MASK UINT64_C(0xfffff)
#define NALLOC_OWNER_REGISTRY_SLOT_SHIFT UINT32_C(43)
#define NALLOC_OWNER_REGISTRY_SLOT_MASK UINT64_C(0xfff)
#define NALLOC_OWNER_REGISTRY_RESERVED_MASK UINT64_C(0xff80000000000000)

#define NALLOC_OWNER_REGISTRY_TOKEN_SLOT_MASK UINT32_C(0xfff)

static uint64_t
nalloc_owner_registry_control_pack(nalloc_owner_registry_state state,
                                   uint32_t publisher_count, uint16_t slot,
                                   uint32_t generation) {
  return (uint64_t)state |
         ((uint64_t)publisher_count << NALLOC_OWNER_REGISTRY_PUBLISHER_SHIFT) |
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
      .publisher_count =
          (uint32_t)((raw >> NALLOC_OWNER_REGISTRY_PUBLISHER_SHIFT) &
                     NALLOC_OWNER_REGISTRY_PUBLISHER_MASK),
      .state =
          (nalloc_owner_registry_state)(raw & NALLOC_OWNER_REGISTRY_STATE_MASK),
  };
}

static uint64_t nalloc_owner_registry_queue_pack(uint32_t version,
                                                 nalloc_page_id head) {
  return ((uint64_t)version << UINT32_C(32)) | (uint64_t)head.value;
}

static uint32_t nalloc_owner_registry_queue_version(uint64_t raw) {
  return (uint32_t)(raw >> UINT32_C(32));
}

static nalloc_page_id nalloc_owner_registry_queue_head(uint64_t raw) {
  return nalloc_page_id_make((uint32_t)raw);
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
    return nalloc_owner_token_is_valid(snapshot.token) &&
           snapshot.publisher_count == 0U;
  case NALLOC_OWNER_REGISTRY_ACTIVE:
  case NALLOC_OWNER_REGISTRY_ABANDONED:
  case NALLOC_OWNER_REGISTRY_ADOPTING:
  case NALLOC_OWNER_REGISTRY_CLOSING:
    return nalloc_owner_token_is_valid(snapshot.token);
  case NALLOC_OWNER_REGISTRY_AVAILABLE:
    return nalloc_owner_token_is_valid(snapshot.token) &&
           snapshot.publisher_count == 0U;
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
  const uint16_t decoded_slot =
      (uint16_t)(token.value & NALLOC_OWNER_REGISTRY_TOKEN_SLOT_MASK);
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
  atomic_init(&record->returned_runs,
              nalloc_owner_registry_queue_pack(0U, nalloc_page_id_invalid()));
  (void)memset(record->padding, 0, sizeof(record->padding));
  return true;
}

bool nalloc_owner_registry_atomics_are_lock_free(
    const nalloc_owner_registry_record *record) {
  return record != NULL && atomic_is_lock_free(&record->control) &&
         atomic_is_lock_free(&record->returned_runs);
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
        NALLOC_OWNER_REGISTRY_QUARANTINED, 0U, slot, previous_generation);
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
      NALLOC_OWNER_REGISTRY_INITIALIZING, 0U, slot, generation);
  uint64_t expected = current;
  if (!atomic_compare_exchange_strong_explicit(
          &record->control, &expected, initializing, memory_order_acq_rel,
          memory_order_acquire)) {
    return nalloc_owner_registry_classify_actual(expected);
  }

  atomic_store_explicit(
      &record->returned_runs,
      nalloc_owner_registry_queue_pack(0U, nalloc_page_id_invalid()),
      memory_order_relaxed);
  (void)memset(record->padding, 0, sizeof(record->padding));

  expected = initializing;
  const uint64_t active = nalloc_owner_registry_control_pack(
      NALLOC_OWNER_REGISTRY_ACTIVE, 0U, slot, generation);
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
nalloc_owner_registry_quarantine_adopting(nalloc_owner_registry_record *record,
                                          nalloc_owner_token token) {
  return nalloc_owner_registry_transition(
      record, token, NALLOC_OWNER_REGISTRY_ADOPTING,
      NALLOC_OWNER_REGISTRY_QUARANTINED, memory_order_release);
}

nalloc_owner_registry_result
nalloc_owner_registry_quarantine_active(nalloc_owner_registry_record *record,
                                        nalloc_owner_token token) {
  if (record == NULL) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  uint64_t current =
      atomic_load_explicit(&record->control, memory_order_acquire);
  for (;;) {
    const nalloc_owner_registry_snapshot snapshot =
        nalloc_owner_registry_control_unpack(current);
    if (!nalloc_owner_registry_matches_token(snapshot, token) ||
        snapshot.state != NALLOC_OWNER_REGISTRY_ACTIVE) {
      return nalloc_owner_registry_snapshot_is_canonical(snapshot)
                 ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
                 : NALLOC_OWNER_REGISTRY_INVALID;
    }
    const uint64_t desired = (current & ~NALLOC_OWNER_REGISTRY_STATE_MASK) |
                             (uint64_t)NALLOC_OWNER_REGISTRY_QUARANTINED;
    if (atomic_compare_exchange_weak_explicit(&record->control, &current,
                                              desired, memory_order_release,
                                              memory_order_relaxed)) {
      return NALLOC_OWNER_REGISTRY_OK;
    }
    /* Publisher-count interference is system progress. Quarantine preserves
     * the current count and never waits for an existing lease to release. */
  }
}

nalloc_owner_registry_result
nalloc_owner_registry_publisher_acquire(nalloc_owner_registry_record *record,
                                        nalloc_owner_token token) {
  if (record == NULL) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  uint64_t current =
      atomic_load_explicit(&record->control, memory_order_acquire);
  for (;;) {
    const nalloc_owner_registry_snapshot snapshot =
        nalloc_owner_registry_control_unpack(current);
    if (!nalloc_owner_registry_matches_token(snapshot, token) ||
        (snapshot.state != NALLOC_OWNER_REGISTRY_ACTIVE &&
         snapshot.state != NALLOC_OWNER_REGISTRY_ABANDONED &&
         snapshot.state != NALLOC_OWNER_REGISTRY_ADOPTING)) {
      return nalloc_owner_registry_snapshot_is_canonical(snapshot)
                 ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
                 : NALLOC_OWNER_REGISTRY_INVALID;
    }
    if (snapshot.publisher_count == NALLOC_OWNER_REGISTRY_PUBLISHER_MAX) {
      return NALLOC_OWNER_REGISTRY_PUBLISHER_EXHAUSTED;
    }
    const uint64_t desired =
        current + (UINT64_C(1) << NALLOC_OWNER_REGISTRY_PUBLISHER_SHIFT);
    if (atomic_compare_exchange_weak_explicit(&record->control, &current,
                                              desired, memory_order_acquire,
                                              memory_order_relaxed)) {
      return NALLOC_OWNER_REGISTRY_OK;
    }
  }
}

nalloc_owner_registry_result
nalloc_owner_registry_publisher_release(nalloc_owner_registry_record *record,
                                        nalloc_owner_token token) {
  if (record == NULL) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  uint64_t current =
      atomic_load_explicit(&record->control, memory_order_relaxed);
  for (;;) {
    const nalloc_owner_registry_snapshot snapshot =
        nalloc_owner_registry_control_unpack(current);
    if (!nalloc_owner_registry_matches_token(snapshot, token) ||
        (snapshot.state != NALLOC_OWNER_REGISTRY_ACTIVE &&
         snapshot.state != NALLOC_OWNER_REGISTRY_ABANDONED &&
         snapshot.state != NALLOC_OWNER_REGISTRY_ADOPTING &&
         snapshot.state != NALLOC_OWNER_REGISTRY_CLOSING &&
         snapshot.state != NALLOC_OWNER_REGISTRY_QUARANTINED) ||
        snapshot.publisher_count == 0U) {
      return nalloc_owner_registry_snapshot_is_canonical(snapshot)
                 ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
                 : NALLOC_OWNER_REGISTRY_INVALID;
    }
    const uint64_t desired =
        current - (UINT64_C(1) << NALLOC_OWNER_REGISTRY_PUBLISHER_SHIFT);
    if (atomic_compare_exchange_weak_explicit(&record->control, &current,
                                              desired, memory_order_release,
                                              memory_order_relaxed)) {
      return NALLOC_OWNER_REGISTRY_OK;
    }
  }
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
      snapshot.state != NALLOC_OWNER_REGISTRY_CLOSING ||
      snapshot.publisher_count != 0U) {
    return nalloc_owner_registry_snapshot_is_canonical(snapshot)
               ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
               : NALLOC_OWNER_REGISTRY_INVALID;
  }
  const uint64_t queue =
      atomic_load_explicit(&record->returned_runs, memory_order_acquire);
  if (nalloc_page_id_is_valid(nalloc_owner_registry_queue_head(queue))) {
    return NALLOC_OWNER_REGISTRY_STATE_MISMATCH;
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

nalloc_owner_registry_result nalloc_owner_registry_return_run(
    nalloc_owner_registry_record *record, nalloc_owner_token token,
    nalloc_page_id run_head_page, nalloc_run_head_record *run_head,
    nalloc_run_head_stamp run_stamp) {
  if (record == NULL || run_head == NULL ||
      !nalloc_page_id_is_valid(run_head_page) ||
      !nalloc_owner_token_equal(token, run_stamp.owner)) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  nalloc_owner_registry_result result =
      nalloc_owner_registry_publisher_acquire(record, token);
  if (result != NALLOC_OWNER_REGISTRY_OK) {
    return result;
  }
  const nalloc_run_head_result begin_result =
      nalloc_run_head_begin_return(run_head, run_stamp);
  if (begin_result != NALLOC_RUN_HEAD_OK) {
    (void)nalloc_owner_registry_publisher_release(record, token);
    return begin_result == NALLOC_RUN_HEAD_INVALID
               ? NALLOC_OWNER_REGISTRY_INVALID
               : NALLOC_OWNER_REGISTRY_STATE_MISMATCH;
  }

  uint64_t current =
      atomic_load_explicit(&record->returned_runs, memory_order_relaxed);
  if (nalloc_owner_registry_queue_version(current) ==
      NALLOC_OWNER_REGISTRY_QUEUE_VERSION_MAX) {
    (void)nalloc_run_head_quarantine(run_head, run_stamp,
                                     NALLOC_RUN_HEAD_RETURNING);
    (void)nalloc_owner_registry_publisher_release(record, token);
    return NALLOC_OWNER_REGISTRY_QUEUE_EXHAUSTED;
  }
  if (nalloc_run_head_publish_returned(
          run_head, run_stamp, nalloc_owner_registry_queue_head(current)) !=
      NALLOC_RUN_HEAD_OK) {
    (void)nalloc_owner_registry_publisher_release(record, token);
    return NALLOC_OWNER_REGISTRY_STATE_MISMATCH;
  }

  for (;;) {
    const uint32_t version = nalloc_owner_registry_queue_version(current);
    if (version == NALLOC_OWNER_REGISTRY_QUEUE_VERSION_MAX) {
      (void)nalloc_run_head_quarantine(run_head, run_stamp,
                                       NALLOC_RUN_HEAD_RETURNED);
      (void)nalloc_owner_registry_publisher_release(record, token);
      return NALLOC_OWNER_REGISTRY_QUEUE_EXHAUSTED;
    }
    if (!nalloc_run_head_returned_next_update(
            run_head, run_stamp, nalloc_owner_registry_queue_head(current))) {
      (void)nalloc_owner_registry_publisher_release(record, token);
      return NALLOC_OWNER_REGISTRY_STATE_MISMATCH;
    }
    const uint64_t desired =
        nalloc_owner_registry_queue_pack(version + UINT32_C(1), run_head_page);
    if (atomic_compare_exchange_weak_explicit(&record->returned_runs, &current,
                                              desired, memory_order_release,
                                              memory_order_relaxed)) {
      break;
    }
  }
  return nalloc_owner_registry_publisher_release(record, token);
}

nalloc_owner_registry_result
nalloc_owner_registry_take_returned_runs(nalloc_owner_registry_record *record,
                                         nalloc_owner_token token,
                                         nalloc_page_id *first_run) {
  if (record == NULL || first_run == NULL) {
    return NALLOC_OWNER_REGISTRY_INVALID;
  }
  const uint64_t control =
      atomic_load_explicit(&record->control, memory_order_acquire);
  const nalloc_owner_registry_snapshot snapshot =
      nalloc_owner_registry_control_unpack(control);
  if (!nalloc_owner_registry_matches_token(snapshot, token) ||
      (snapshot.state != NALLOC_OWNER_REGISTRY_ACTIVE &&
       snapshot.state != NALLOC_OWNER_REGISTRY_ABANDONED &&
       snapshot.state != NALLOC_OWNER_REGISTRY_ADOPTING &&
       snapshot.state != NALLOC_OWNER_REGISTRY_CLOSING)) {
    return nalloc_owner_registry_snapshot_is_canonical(snapshot)
               ? NALLOC_OWNER_REGISTRY_STATE_MISMATCH
               : NALLOC_OWNER_REGISTRY_INVALID;
  }

  uint64_t current =
      atomic_load_explicit(&record->returned_runs, memory_order_acquire);
  for (;;) {
    const nalloc_page_id head = nalloc_owner_registry_queue_head(current);
    if (!nalloc_page_id_is_valid(head)) {
      *first_run = head;
      return NALLOC_OWNER_REGISTRY_OK;
    }
    const uint32_t version = nalloc_owner_registry_queue_version(current);
    const uint64_t desired = nalloc_owner_registry_queue_pack(
        version == NALLOC_OWNER_REGISTRY_QUEUE_VERSION_MAX
            ? version
            : version + UINT32_C(1),
        nalloc_page_id_invalid());
    if (atomic_compare_exchange_weak_explicit(&record->returned_runs, &current,
                                              desired, memory_order_acquire,
                                              memory_order_acquire)) {
      *first_run = head;
      return NALLOC_OWNER_REGISTRY_OK;
    }
  }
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
  const uint64_t queue =
      atomic_load_explicit(&record->returned_runs, memory_order_acquire);
  if (snapshot.state == NALLOC_OWNER_REGISTRY_INITIALIZING) {
    return true;
  }
  if ((snapshot.state == NALLOC_OWNER_REGISTRY_UNINITIALIZED ||
       snapshot.state == NALLOC_OWNER_REGISTRY_AVAILABLE) &&
      nalloc_page_id_is_valid(nalloc_owner_registry_queue_head(queue))) {
    return false;
  }
  for (size_t index = 0U; index < sizeof(record->padding); ++index) {
    if (record->padding[index] != 0U) {
      return false;
    }
  }
  return true;
}
