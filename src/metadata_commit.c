#include "nalloc/internal/metadata_commit.h"

#define NALLOC_METADATA_COMMIT_STATE_BITS UINT32_C(3)
#define NALLOC_METADATA_COMMIT_GENERATION_SHIFT                                \
  NALLOC_METADATA_COMMIT_STATE_BITS
#define NALLOC_METADATA_COMMIT_OWNER_SHIFT UINT32_C(32)
#define NALLOC_METADATA_COMMIT_STATE_MASK UINT64_C(0x7)
#define NALLOC_METADATA_COMMIT_GENERATION_MASK                                 \
  (UINT64_C(0x1fffffff) << NALLOC_METADATA_COMMIT_GENERATION_SHIFT)

static uint64_t nalloc_metadata_commit_pack(nalloc_metadata_commit_state state,
                                            uint32_t generation,
                                            nalloc_owner_token owner) {
  return (uint64_t)state |
         ((uint64_t)generation << NALLOC_METADATA_COMMIT_GENERATION_SHIFT) |
         ((uint64_t)owner.value << NALLOC_METADATA_COMMIT_OWNER_SHIFT);
}

static nalloc_metadata_commit_state
nalloc_metadata_commit_raw_state(uint64_t raw) {
  return (nalloc_metadata_commit_state)(raw &
                                        NALLOC_METADATA_COMMIT_STATE_MASK);
}

static uint32_t nalloc_metadata_commit_raw_generation(uint64_t raw) {
  return (uint32_t)((raw & NALLOC_METADATA_COMMIT_GENERATION_MASK) >>
                    NALLOC_METADATA_COMMIT_GENERATION_SHIFT);
}

static nalloc_owner_token nalloc_metadata_commit_raw_owner(uint64_t raw) {
  return nalloc_owner_token_make(
      (uint32_t)(raw >> NALLOC_METADATA_COMMIT_OWNER_SHIFT));
}

static bool
nalloc_metadata_commit_stamp_is_valid(nalloc_metadata_commit_stamp stamp) {
  return nalloc_owner_token_is_valid(stamp.owner) && stamp.generation != 0U &&
         stamp.generation <= NALLOC_METADATA_COMMIT_GENERATION_MAX;
}

static bool nalloc_metadata_commit_raw_is_canonical(uint64_t raw) {
  const nalloc_metadata_commit_state state =
      nalloc_metadata_commit_raw_state(raw);
  const uint32_t generation = nalloc_metadata_commit_raw_generation(raw);
  const nalloc_owner_token owner = nalloc_metadata_commit_raw_owner(raw);
  switch (state) {
  case NALLOC_METADATA_UNCOMMITTED:
    return generation == 0U ? raw == 0U : !nalloc_owner_token_is_valid(owner);
  case NALLOC_METADATA_COMMITTED:
    return generation != 0U && !nalloc_owner_token_is_valid(owner);
  case NALLOC_METADATA_COMMITTING:
  case NALLOC_METADATA_ROLLING_BACK:
    return generation != 0U && nalloc_owner_token_is_valid(owner);
  case NALLOC_METADATA_QUARANTINED:
    return generation != 0U;
  default:
    return false;
  }
}

bool nalloc_metadata_commit_atomic_is_lock_free(
    const nalloc_metadata_commit_record *record) {
  return record != NULL && atomic_is_lock_free(&record->word);
}

bool nalloc_metadata_commit_initialize(nalloc_metadata_commit_record *record) {
  if (record == NULL) {
    return false;
  }
  atomic_init(&record->word, UINT64_C(0));
  return nalloc_metadata_commit_atomic_is_lock_free(record);
}

bool nalloc_metadata_commit_array_initialize(
    nalloc_metadata_commit_record *records, size_t record_count) {
  if (records == NULL || record_count == 0U ||
      !nalloc_metadata_commit_atomic_is_lock_free(records)) {
    return false;
  }
  for (size_t index = 0U; index < record_count; ++index) {
    atomic_init(&records[index].word, UINT64_C(0));
  }
  return true;
}

static nalloc_metadata_commit_try_result
nalloc_metadata_commit_classify_try(uint64_t observed) {
  if (!nalloc_metadata_commit_raw_is_canonical(observed)) {
    return NALLOC_METADATA_COMMIT_TRY_INVALID;
  }
  switch (nalloc_metadata_commit_raw_state(observed)) {
  case NALLOC_METADATA_COMMITTED:
    return NALLOC_METADATA_COMMIT_READY;
  case NALLOC_METADATA_COMMITTING:
  case NALLOC_METADATA_ROLLING_BACK:
  case NALLOC_METADATA_UNCOMMITTED:
    return NALLOC_METADATA_COMMIT_SKIP;
  case NALLOC_METADATA_QUARANTINED:
    return NALLOC_METADATA_COMMIT_QUARANTINED;
  default:
    return NALLOC_METADATA_COMMIT_TRY_INVALID;
  }
}

static nalloc_metadata_commit_result
nalloc_metadata_commit_cas_release(nalloc_metadata_commit_record *record,
                                   uint64_t expected, uint64_t desired) {
  if (record == NULL) {
    return NALLOC_METADATA_COMMIT_INVALID;
  }
  if (atomic_compare_exchange_strong_explicit(&record->word, &expected, desired,
                                              memory_order_release,
                                              memory_order_relaxed)) {
    return NALLOC_METADATA_COMMIT_OK;
  }
  return nalloc_metadata_commit_raw_is_canonical(expected)
             ? NALLOC_METADATA_COMMIT_STATE_MISMATCH
             : NALLOC_METADATA_COMMIT_INVALID;
}

nalloc_metadata_commit_try_result
nalloc_metadata_commit_try_begin(nalloc_metadata_commit_record *record,
                                 nalloc_owner_token owner,
                                 nalloc_metadata_commit_stamp *stamp) {
  if (record == NULL || stamp == NULL || !nalloc_owner_token_is_valid(owner)) {
    return NALLOC_METADATA_COMMIT_TRY_INVALID;
  }
  uint64_t expected = atomic_load_explicit(&record->word, memory_order_acquire);
  if (!nalloc_metadata_commit_raw_is_canonical(expected)) {
    return NALLOC_METADATA_COMMIT_TRY_INVALID;
  }
  if (nalloc_metadata_commit_raw_state(expected) !=
      NALLOC_METADATA_UNCOMMITTED) {
    return nalloc_metadata_commit_classify_try(expected);
  }
  const uint32_t generation = nalloc_metadata_commit_raw_generation(expected);
  if (generation == NALLOC_METADATA_COMMIT_GENERATION_MAX) {
    const uint64_t quarantined = nalloc_metadata_commit_pack(
        NALLOC_METADATA_QUARANTINED, generation, nalloc_owner_token_invalid());
    if (atomic_compare_exchange_strong_explicit(
            &record->word, &expected, quarantined, memory_order_acq_rel,
            memory_order_acquire)) {
      return NALLOC_METADATA_COMMIT_GENERATION_EXHAUSTED;
    }
    return nalloc_metadata_commit_classify_try(expected);
  }
  const nalloc_metadata_commit_stamp next = {
      .owner = owner,
      .generation = generation + UINT32_C(1),
  };
  if (!atomic_compare_exchange_strong_explicit(
          &record->word, &expected,
          nalloc_metadata_commit_pack(NALLOC_METADATA_COMMITTING,
                                      next.generation, next.owner),
          memory_order_acq_rel, memory_order_acquire)) {
    return nalloc_metadata_commit_classify_try(expected);
  }
  *stamp = next;
  return NALLOC_METADATA_COMMIT_ACQUIRED;
}

static nalloc_metadata_commit_result nalloc_metadata_commit_stamp_transition(
    nalloc_metadata_commit_record *record, nalloc_metadata_commit_stamp stamp,
    nalloc_metadata_commit_state expected_state,
    nalloc_metadata_commit_state desired_state,
    nalloc_owner_token desired_owner) {
  if (!nalloc_metadata_commit_stamp_is_valid(stamp)) {
    return NALLOC_METADATA_COMMIT_INVALID;
  }
  return nalloc_metadata_commit_cas_release(
      record,
      nalloc_metadata_commit_pack(expected_state, stamp.generation,
                                  stamp.owner),
      nalloc_metadata_commit_pack(desired_state, stamp.generation,
                                  desired_owner));
}

nalloc_metadata_commit_result
nalloc_metadata_commit_publish(nalloc_metadata_commit_record *record,
                               nalloc_metadata_commit_stamp stamp) {
  return nalloc_metadata_commit_stamp_transition(
      record, stamp, NALLOC_METADATA_COMMITTING, NALLOC_METADATA_COMMITTED,
      nalloc_owner_token_invalid());
}

nalloc_metadata_commit_result
nalloc_metadata_commit_abort_unstarted(nalloc_metadata_commit_record *record,
                                       nalloc_metadata_commit_stamp stamp) {
  return nalloc_metadata_commit_stamp_transition(
      record, stamp, NALLOC_METADATA_COMMITTING, NALLOC_METADATA_UNCOMMITTED,
      nalloc_owner_token_invalid());
}

nalloc_metadata_commit_result
nalloc_metadata_commit_begin_rollback(nalloc_metadata_commit_record *record,
                                      nalloc_metadata_commit_stamp stamp) {
  return nalloc_metadata_commit_stamp_transition(
      record, stamp, NALLOC_METADATA_COMMITTING, NALLOC_METADATA_ROLLING_BACK,
      stamp.owner);
}

nalloc_metadata_commit_result
nalloc_metadata_commit_finish_rollback(nalloc_metadata_commit_record *record,
                                       nalloc_metadata_commit_stamp stamp) {
  return nalloc_metadata_commit_stamp_transition(
      record, stamp, NALLOC_METADATA_ROLLING_BACK, NALLOC_METADATA_UNCOMMITTED,
      nalloc_owner_token_invalid());
}

nalloc_metadata_commit_result
nalloc_metadata_commit_quarantine(nalloc_metadata_commit_record *record,
                                  nalloc_metadata_commit_stamp stamp,
                                  nalloc_metadata_commit_state expected_state) {
  if (expected_state != NALLOC_METADATA_COMMITTING &&
      expected_state != NALLOC_METADATA_ROLLING_BACK) {
    return NALLOC_METADATA_COMMIT_INVALID;
  }
  return nalloc_metadata_commit_stamp_transition(
      record, stamp, expected_state, NALLOC_METADATA_QUARANTINED, stamp.owner);
}

nalloc_metadata_commit_try_result nalloc_metadata_commit_try_recover(
    nalloc_metadata_commit_record *record,
    nalloc_metadata_commit_stamp stalled_stamp, nalloc_owner_token new_owner,
    nalloc_metadata_commit_stamp *recovery_stamp) {
  if (record == NULL || recovery_stamp == NULL ||
      !nalloc_metadata_commit_stamp_is_valid(stalled_stamp) ||
      !nalloc_owner_token_is_valid(new_owner) ||
      nalloc_owner_token_equal(stalled_stamp.owner, new_owner)) {
    return NALLOC_METADATA_COMMIT_TRY_INVALID;
  }
  uint64_t expected = nalloc_metadata_commit_pack(NALLOC_METADATA_COMMITTING,
                                                  stalled_stamp.generation,
                                                  stalled_stamp.owner);
  if (stalled_stamp.generation == NALLOC_METADATA_COMMIT_GENERATION_MAX) {
    const uint64_t quarantined = nalloc_metadata_commit_pack(
        NALLOC_METADATA_QUARANTINED, stalled_stamp.generation,
        stalled_stamp.owner);
    if (atomic_compare_exchange_strong_explicit(
            &record->word, &expected, quarantined, memory_order_acq_rel,
            memory_order_acquire)) {
      return NALLOC_METADATA_COMMIT_GENERATION_EXHAUSTED;
    }
    return nalloc_metadata_commit_classify_try(expected);
  }
  const nalloc_metadata_commit_stamp next = {
      .owner = new_owner,
      .generation = stalled_stamp.generation + UINT32_C(1),
  };
  if (!atomic_compare_exchange_strong_explicit(
          &record->word, &expected,
          nalloc_metadata_commit_pack(NALLOC_METADATA_COMMITTING,
                                      next.generation, next.owner),
          memory_order_acq_rel, memory_order_acquire)) {
    return nalloc_metadata_commit_classify_try(expected);
  }
  *recovery_stamp = next;
  return NALLOC_METADATA_COMMIT_ACQUIRED;
}

bool nalloc_metadata_commit_snapshot_read(
    const nalloc_metadata_commit_record *record,
    nalloc_metadata_commit_snapshot *snapshot) {
  if (record == NULL || snapshot == NULL) {
    return false;
  }
  const uint64_t raw =
      atomic_load_explicit(&record->word, memory_order_acquire);
  snapshot->raw = raw;
  snapshot->state = nalloc_metadata_commit_raw_state(raw);
  snapshot->generation = nalloc_metadata_commit_raw_generation(raw);
  snapshot->owner = snapshot->state == NALLOC_METADATA_COMMITTING ||
                            snapshot->state == NALLOC_METADATA_ROLLING_BACK ||
                            snapshot->state == NALLOC_METADATA_QUARANTINED
                        ? nalloc_metadata_commit_raw_owner(raw)
                        : nalloc_owner_token_invalid();
  return true;
}

bool nalloc_metadata_commit_is_canonical(
    const nalloc_metadata_commit_record *record) {
  return record != NULL &&
         nalloc_metadata_commit_raw_is_canonical(
             atomic_load_explicit(&record->word, memory_order_acquire));
}
