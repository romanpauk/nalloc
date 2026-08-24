#include "nalloc/internal/chunk_lifecycle.h"

#define NALLOC_CHUNK_LIFECYCLE_STATE_BITS UINT32_C(3)
#define NALLOC_CHUNK_LIFECYCLE_GENERATION_SHIFT                                \
  NALLOC_CHUNK_LIFECYCLE_STATE_BITS
#define NALLOC_CHUNK_LIFECYCLE_OWNER_SHIFT UINT32_C(32)
#define NALLOC_CHUNK_LIFECYCLE_STATE_MASK UINT64_C(0x7)
#define NALLOC_CHUNK_LIFECYCLE_GENERATION_MASK                                 \
  (UINT64_C(0x1fffffff) << NALLOC_CHUNK_LIFECYCLE_GENERATION_SHIFT)

static uint64_t nalloc_chunk_lifecycle_pack(nalloc_chunk_lifecycle_state state,
                                            uint32_t generation,
                                            nalloc_owner_token owner) {
  return (uint64_t)state |
         ((uint64_t)generation << NALLOC_CHUNK_LIFECYCLE_GENERATION_SHIFT) |
         ((uint64_t)owner.value << NALLOC_CHUNK_LIFECYCLE_OWNER_SHIFT);
}

static nalloc_chunk_lifecycle_state
nalloc_chunk_lifecycle_raw_state(uint64_t raw) {
  return (nalloc_chunk_lifecycle_state)(raw &
                                        NALLOC_CHUNK_LIFECYCLE_STATE_MASK);
}

static uint32_t nalloc_chunk_lifecycle_raw_generation(uint64_t raw) {
  return (uint32_t)((raw & NALLOC_CHUNK_LIFECYCLE_GENERATION_MASK) >>
                    NALLOC_CHUNK_LIFECYCLE_GENERATION_SHIFT);
}

static nalloc_owner_token nalloc_chunk_lifecycle_raw_owner(uint64_t raw) {
  return nalloc_owner_token_make(
      (uint32_t)(raw >> NALLOC_CHUNK_LIFECYCLE_OWNER_SHIFT));
}

static bool nalloc_chunk_owner_stamp_is_valid(nalloc_chunk_owner_stamp stamp) {
  return nalloc_owner_token_is_valid(stamp.owner) && stamp.generation != 0U &&
         stamp.generation <= NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX;
}

static bool nalloc_chunk_lifecycle_raw_is_canonical(uint64_t raw) {
  const nalloc_chunk_lifecycle_state state =
      nalloc_chunk_lifecycle_raw_state(raw);
  const uint32_t generation = nalloc_chunk_lifecycle_raw_generation(raw);
  const nalloc_owner_token owner = nalloc_chunk_lifecycle_raw_owner(raw);
  switch (state) {
  case NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED:
    return raw == 0U;
  case NALLOC_CHUNK_LIFECYCLE_INITIALIZING:
  case NALLOC_CHUNK_LIFECYCLE_OWNED:
  case NALLOC_CHUNK_LIFECYCLE_RETIRING:
  case NALLOC_CHUNK_LIFECYCLE_ABANDONED:
  case NALLOC_CHUNK_LIFECYCLE_ADOPTING:
    return generation != 0U && nalloc_owner_token_is_valid(owner);
  case NALLOC_CHUNK_LIFECYCLE_AVAILABLE:
    return generation != 0U && !nalloc_owner_token_is_valid(owner);
  case NALLOC_CHUNK_LIFECYCLE_QUARANTINED:
    return generation != 0U;
  default:
    return false;
  }
}

bool nalloc_chunk_lifecycle_atomic_is_lock_free(
    const nalloc_chunk_lifecycle_record *record) {
  return record != NULL && atomic_is_lock_free(&record->word);
}

bool nalloc_chunk_lifecycle_initialize(nalloc_chunk_lifecycle_record *record) {
  if (record == NULL) {
    return false;
  }
  atomic_init(&record->word, UINT64_C(0));
  return nalloc_chunk_lifecycle_atomic_is_lock_free(record);
}

bool nalloc_chunk_lifecycle_array_initialize(
    nalloc_chunk_lifecycle_record *records, size_t record_count) {
  if (records == NULL || record_count == 0U ||
      !nalloc_chunk_lifecycle_atomic_is_lock_free(records)) {
    return false;
  }
  for (size_t index = 0U; index < record_count; ++index) {
    atomic_init(&records[index].word, UINT64_C(0));
  }
  return true;
}

static nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_cas_failure(uint64_t observed) {
  return nalloc_chunk_lifecycle_raw_is_canonical(observed)
             ? NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH
             : NALLOC_CHUNK_LIFECYCLE_INVALID;
}

static nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_cas_release(nalloc_chunk_lifecycle_record *record,
                                   uint64_t expected, uint64_t desired) {
  if (record == NULL) {
    return NALLOC_CHUNK_LIFECYCLE_INVALID;
  }
  if (atomic_compare_exchange_strong_explicit(&record->word, &expected, desired,
                                              memory_order_release,
                                              memory_order_relaxed)) {
    return NALLOC_CHUNK_LIFECYCLE_OK;
  }
  return nalloc_chunk_lifecycle_cas_failure(expected);
}

static nalloc_chunk_lifecycle_result nalloc_chunk_lifecycle_cas_acquire_release(
    nalloc_chunk_lifecycle_record *record, uint64_t expected,
    uint64_t desired) {
  if (record == NULL) {
    return NALLOC_CHUNK_LIFECYCLE_INVALID;
  }
  if (atomic_compare_exchange_strong_explicit(&record->word, &expected, desired,
                                              memory_order_acq_rel,
                                              memory_order_relaxed)) {
    return NALLOC_CHUNK_LIFECYCLE_OK;
  }
  return nalloc_chunk_lifecycle_cas_failure(expected);
}

static nalloc_chunk_lifecycle_result nalloc_chunk_lifecycle_stamp_transition(
    nalloc_chunk_lifecycle_record *record, nalloc_chunk_owner_stamp stamp,
    nalloc_chunk_lifecycle_state expected_state,
    nalloc_chunk_lifecycle_state desired_state,
    nalloc_owner_token desired_owner) {
  if (!nalloc_chunk_owner_stamp_is_valid(stamp)) {
    return NALLOC_CHUNK_LIFECYCLE_INVALID;
  }
  return nalloc_chunk_lifecycle_cas_release(
      record,
      nalloc_chunk_lifecycle_pack(expected_state, stamp.generation,
                                  stamp.owner),
      nalloc_chunk_lifecycle_pack(desired_state, stamp.generation,
                                  desired_owner));
}

nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_begin_claimed(nalloc_chunk_lifecycle_record *record,
                                     nalloc_owner_token owner,
                                     nalloc_chunk_owner_stamp *stamp) {
  if (record == NULL || stamp == NULL || !nalloc_owner_token_is_valid(owner)) {
    return NALLOC_CHUNK_LIFECYCLE_INVALID;
  }
  uint64_t expected = atomic_load_explicit(&record->word, memory_order_acquire);
  if (!nalloc_chunk_lifecycle_raw_is_canonical(expected)) {
    return NALLOC_CHUNK_LIFECYCLE_INVALID;
  }
  const nalloc_chunk_lifecycle_state state =
      nalloc_chunk_lifecycle_raw_state(expected);
  if (state != NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED &&
      state != NALLOC_CHUNK_LIFECYCLE_AVAILABLE) {
    return NALLOC_CHUNK_LIFECYCLE_STATE_MISMATCH;
  }
  const uint32_t generation = nalloc_chunk_lifecycle_raw_generation(expected);
  if (generation == NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX) {
    const uint64_t quarantined = nalloc_chunk_lifecycle_pack(
        NALLOC_CHUNK_LIFECYCLE_QUARANTINED, generation,
        nalloc_chunk_lifecycle_raw_owner(expected));
    const nalloc_chunk_lifecycle_result result =
        nalloc_chunk_lifecycle_cas_acquire_release(record, expected,
                                                   quarantined);
    return result == NALLOC_CHUNK_LIFECYCLE_OK
               ? NALLOC_CHUNK_LIFECYCLE_GENERATION_EXHAUSTED
               : result;
  }
  const nalloc_chunk_owner_stamp next = {
      .owner = owner,
      .generation = generation + UINT32_C(1),
  };
  const nalloc_chunk_lifecycle_result result =
      nalloc_chunk_lifecycle_cas_acquire_release(
          record, expected,
          nalloc_chunk_lifecycle_pack(NALLOC_CHUNK_LIFECYCLE_INITIALIZING,
                                      next.generation, next.owner));
  if (result == NALLOC_CHUNK_LIFECYCLE_OK) {
    *stamp = next;
  }
  return result;
}

nalloc_chunk_lifecycle_result nalloc_chunk_lifecycle_publish_initialized(
    nalloc_chunk_lifecycle_record *record, nalloc_chunk_owner_stamp stamp) {
  return nalloc_chunk_lifecycle_stamp_transition(
      record, stamp, NALLOC_CHUNK_LIFECYCLE_INITIALIZING,
      NALLOC_CHUNK_LIFECYCLE_OWNED, stamp.owner);
}

nalloc_chunk_lifecycle_result nalloc_chunk_lifecycle_abort_initialization(
    nalloc_chunk_lifecycle_record *record, nalloc_chunk_owner_stamp stamp) {
  return nalloc_chunk_lifecycle_stamp_transition(
      record, stamp, NALLOC_CHUNK_LIFECYCLE_INITIALIZING,
      NALLOC_CHUNK_LIFECYCLE_AVAILABLE, nalloc_owner_token_invalid());
}

nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_begin_retire(nalloc_chunk_lifecycle_record *record,
                                    nalloc_chunk_owner_stamp stamp) {
  return nalloc_chunk_lifecycle_stamp_transition(
      record, stamp, NALLOC_CHUNK_LIFECYCLE_OWNED,
      NALLOC_CHUNK_LIFECYCLE_RETIRING, stamp.owner);
}

nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_finish_retire(nalloc_chunk_lifecycle_record *record,
                                     nalloc_chunk_owner_stamp stamp) {
  return nalloc_chunk_lifecycle_stamp_transition(
      record, stamp, NALLOC_CHUNK_LIFECYCLE_RETIRING,
      NALLOC_CHUNK_LIFECYCLE_AVAILABLE, nalloc_owner_token_invalid());
}

nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_publish_abandoned(nalloc_chunk_lifecycle_record *record,
                                         nalloc_chunk_owner_stamp stamp) {
  return nalloc_chunk_lifecycle_stamp_transition(
      record, stamp, NALLOC_CHUNK_LIFECYCLE_OWNED,
      NALLOC_CHUNK_LIFECYCLE_ABANDONED, stamp.owner);
}

nalloc_chunk_lifecycle_result nalloc_chunk_lifecycle_begin_adoption(
    nalloc_chunk_lifecycle_record *record,
    nalloc_chunk_owner_stamp abandoned_stamp, nalloc_owner_token new_owner,
    nalloc_chunk_owner_stamp *adopting_stamp) {
  if (record == NULL || adopting_stamp == NULL ||
      !nalloc_chunk_owner_stamp_is_valid(abandoned_stamp) ||
      !nalloc_owner_token_is_valid(new_owner) ||
      nalloc_owner_token_equal(abandoned_stamp.owner, new_owner)) {
    return NALLOC_CHUNK_LIFECYCLE_INVALID;
  }
  const uint64_t expected = nalloc_chunk_lifecycle_pack(
      NALLOC_CHUNK_LIFECYCLE_ABANDONED, abandoned_stamp.generation,
      abandoned_stamp.owner);
  if (abandoned_stamp.generation == NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX) {
    const uint64_t quarantined = nalloc_chunk_lifecycle_pack(
        NALLOC_CHUNK_LIFECYCLE_QUARANTINED, abandoned_stamp.generation,
        abandoned_stamp.owner);
    const nalloc_chunk_lifecycle_result result =
        nalloc_chunk_lifecycle_cas_acquire_release(record, expected,
                                                   quarantined);
    return result == NALLOC_CHUNK_LIFECYCLE_OK
               ? NALLOC_CHUNK_LIFECYCLE_GENERATION_EXHAUSTED
               : result;
  }
  const nalloc_chunk_owner_stamp next = {
      .owner = new_owner,
      .generation = abandoned_stamp.generation + UINT32_C(1),
  };
  const nalloc_chunk_lifecycle_result result =
      nalloc_chunk_lifecycle_cas_acquire_release(
          record, expected,
          nalloc_chunk_lifecycle_pack(NALLOC_CHUNK_LIFECYCLE_ADOPTING,
                                      next.generation, next.owner));
  if (result == NALLOC_CHUNK_LIFECYCLE_OK) {
    *adopting_stamp = next;
  }
  return result;
}

nalloc_chunk_lifecycle_result nalloc_chunk_lifecycle_publish_adopted(
    nalloc_chunk_lifecycle_record *record,
    nalloc_chunk_owner_stamp adopting_stamp) {
  return nalloc_chunk_lifecycle_stamp_transition(
      record, adopting_stamp, NALLOC_CHUNK_LIFECYCLE_ADOPTING,
      NALLOC_CHUNK_LIFECYCLE_OWNED, adopting_stamp.owner);
}

nalloc_chunk_lifecycle_result nalloc_chunk_lifecycle_restore_abandoned(
    nalloc_chunk_lifecycle_record *record,
    nalloc_chunk_owner_stamp adopting_stamp, nalloc_owner_token old_owner,
    nalloc_chunk_owner_stamp *abandoned_stamp) {
  if (abandoned_stamp == NULL || !nalloc_owner_token_is_valid(old_owner) ||
      nalloc_owner_token_equal(adopting_stamp.owner, old_owner)) {
    return NALLOC_CHUNK_LIFECYCLE_INVALID;
  }
  const nalloc_chunk_lifecycle_result result =
      nalloc_chunk_lifecycle_stamp_transition(
          record, adopting_stamp, NALLOC_CHUNK_LIFECYCLE_ADOPTING,
          NALLOC_CHUNK_LIFECYCLE_ABANDONED, old_owner);
  if (result == NALLOC_CHUNK_LIFECYCLE_OK) {
    *abandoned_stamp = (nalloc_chunk_owner_stamp){
        .owner = old_owner,
        .generation = adopting_stamp.generation,
    };
  }
  return result;
}

nalloc_chunk_lifecycle_result
nalloc_chunk_lifecycle_quarantine(nalloc_chunk_lifecycle_record *record,
                                  nalloc_chunk_owner_stamp stamp,
                                  nalloc_chunk_lifecycle_state expected_state) {
  if (expected_state != NALLOC_CHUNK_LIFECYCLE_INITIALIZING &&
      expected_state != NALLOC_CHUNK_LIFECYCLE_RETIRING &&
      expected_state != NALLOC_CHUNK_LIFECYCLE_ADOPTING) {
    return NALLOC_CHUNK_LIFECYCLE_INVALID;
  }
  return nalloc_chunk_lifecycle_stamp_transition(
      record, stamp, expected_state, NALLOC_CHUNK_LIFECYCLE_QUARANTINED,
      stamp.owner);
}

bool nalloc_chunk_lifecycle_snapshot_read(
    const nalloc_chunk_lifecycle_record *record,
    nalloc_chunk_lifecycle_snapshot *snapshot) {
  if (record == NULL || snapshot == NULL) {
    return false;
  }
  const uint64_t raw =
      atomic_load_explicit(&record->word, memory_order_acquire);
  snapshot->raw = raw;
  snapshot->state = nalloc_chunk_lifecycle_raw_state(raw);
  snapshot->generation = nalloc_chunk_lifecycle_raw_generation(raw);
  snapshot->owner = snapshot->state == NALLOC_CHUNK_LIFECYCLE_UNINITIALIZED
                        ? nalloc_owner_token_invalid()
                        : nalloc_chunk_lifecycle_raw_owner(raw);
  return true;
}

bool nalloc_chunk_lifecycle_is_canonical(
    const nalloc_chunk_lifecycle_record *record) {
  return record != NULL &&
         nalloc_chunk_lifecycle_raw_is_canonical(
             atomic_load_explicit(&record->word, memory_order_acquire));
}
