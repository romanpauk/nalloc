#include "nalloc/internal/run_head.h"

#include <limits.h>
#include <string.h>

#define NALLOC_RUN_HEAD_STATE_BITS UINT32_C(3)
#define NALLOC_RUN_HEAD_STATE_MASK UINT64_C(0x7)
#define NALLOC_RUN_HEAD_GENERATION_SHIFT NALLOC_RUN_HEAD_STATE_BITS
#define NALLOC_RUN_HEAD_OWNER_SHIFT UINT32_C(32)

static uint64_t nalloc_run_head_pack(nalloc_run_head_state state,
                                     uint32_t generation,
                                     nalloc_owner_token owner) {
  return (uint64_t)state |
         ((uint64_t)generation << NALLOC_RUN_HEAD_GENERATION_SHIFT) |
         ((uint64_t)owner.value << NALLOC_RUN_HEAD_OWNER_SHIFT);
}

static nalloc_run_head_snapshot nalloc_run_head_unpack(uint64_t raw) {
  return (nalloc_run_head_snapshot){
      .raw = raw,
      .owner = nalloc_owner_token_make(
          (uint32_t)(raw >> NALLOC_RUN_HEAD_OWNER_SHIFT)),
      .generation = (uint32_t)((raw >> NALLOC_RUN_HEAD_GENERATION_SHIFT) &
                               NALLOC_RUN_HEAD_GENERATION_MAX),
      .state = (nalloc_run_head_state)(raw & NALLOC_RUN_HEAD_STATE_MASK),
  };
}

static bool
nalloc_run_head_snapshot_is_canonical(nalloc_run_head_snapshot snapshot) {
  switch (snapshot.state) {
  case NALLOC_RUN_HEAD_UNINITIALIZED:
    return snapshot.raw == 0U;
  case NALLOC_RUN_HEAD_AVAILABLE:
    return snapshot.generation != 0U &&
           !nalloc_owner_token_is_valid(snapshot.owner);
  case NALLOC_RUN_HEAD_QUARANTINED:
    return snapshot.generation != 0U;
  case NALLOC_RUN_HEAD_INITIALIZING:
  case NALLOC_RUN_HEAD_LIVE:
  case NALLOC_RUN_HEAD_RETURNING:
  case NALLOC_RUN_HEAD_RETURNED:
  case NALLOC_RUN_HEAD_RETIRING:
    return snapshot.generation != 0U &&
           nalloc_owner_token_is_valid(snapshot.owner);
  default:
    return false;
  }
}

static bool nalloc_run_head_stamp_is_valid(nalloc_run_head_stamp stamp) {
  return nalloc_owner_token_is_valid(stamp.owner) && stamp.generation != 0U &&
         stamp.generation <= NALLOC_RUN_HEAD_GENERATION_MAX;
}

static bool
nalloc_run_head_snapshot_matches(const nalloc_run_head_record *record,
                                 nalloc_run_head_stamp stamp,
                                 nalloc_run_head_state expected_state);

static bool nalloc_run_head_fields_are_valid(nalloc_run_head_fields fields) {
  return fields.usable_size != 0U &&
         fields.page_count >= NALLOC_RUN_HEAD_MIN_PAGES &&
         fields.page_count <= NALLOC_CHUNK_PAGES &&
         fields.numa_node != NALLOC_RUN_HEAD_NUMA_NODE_INVALID &&
         fields.alignment_shift < sizeof(uintptr_t) * CHAR_BIT &&
         (fields.flags & (uint8_t)~NALLOC_RUN_HEAD_FLAG_MASK) == 0U;
}

bool nalloc_run_head_initialize(nalloc_run_head_record *record) {
  if (record == NULL) {
    return false;
  }
  atomic_init(&record->word, UINT64_C(0));
  record->next_returned = nalloc_page_id_invalid();
  record->usable_size = 0U;
  record->page_count = 0U;
  record->returned_offset = 0U;
  record->numa_node = 0U;
  record->alignment_shift = 0U;
  record->flags = 0U;
  record->reserved = 0U;
  return true;
}

bool nalloc_run_head_array_initialize(nalloc_run_head_record *records,
                                      size_t record_count) {
  if (records == NULL || record_count == 0U) {
    return false;
  }
  for (size_t index = 0U; index < record_count; ++index) {
    (void)nalloc_run_head_initialize(&records[index]);
  }
  return true;
}

bool nalloc_run_head_atomic_is_lock_free(const nalloc_run_head_record *record) {
  return record != NULL && atomic_is_lock_free(&record->word);
}

static nalloc_run_head_result nalloc_run_head_classify_actual(uint64_t raw) {
  return nalloc_run_head_snapshot_is_canonical(nalloc_run_head_unpack(raw))
             ? NALLOC_RUN_HEAD_STATE_MISMATCH
             : NALLOC_RUN_HEAD_INVALID;
}

// Atomic transition dimensions deliberately retain their exact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_run_head_result
nalloc_run_head_cas(nalloc_run_head_record *record, uint64_t expected,
                    uint64_t desired, memory_order success_order,
                    memory_order failure_order) {
  uint64_t actual = expected;
  if (atomic_compare_exchange_strong_explicit(&record->word, &actual, desired,
                                              success_order, failure_order)) {
    return NALLOC_RUN_HEAD_OK;
  }
  return nalloc_run_head_classify_actual(actual);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_run_head_result nalloc_run_head_activate(nalloc_run_head_record *record,
                                                nalloc_owner_token owner,
                                                nalloc_run_head_fields fields,
                                                nalloc_run_head_stamp *stamp) {
  if (record == NULL || stamp == NULL || !nalloc_owner_token_is_valid(owner) ||
      !nalloc_run_head_fields_are_valid(fields)) {
    return NALLOC_RUN_HEAD_INVALID;
  }
  const uint64_t current =
      atomic_load_explicit(&record->word, memory_order_acquire);
  const nalloc_run_head_snapshot snapshot = nalloc_run_head_unpack(current);
  if (!nalloc_run_head_snapshot_is_canonical(snapshot) ||
      (snapshot.state != NALLOC_RUN_HEAD_UNINITIALIZED &&
       snapshot.state != NALLOC_RUN_HEAD_AVAILABLE)) {
    return nalloc_run_head_snapshot_is_canonical(snapshot)
               ? NALLOC_RUN_HEAD_STATE_MISMATCH
               : NALLOC_RUN_HEAD_INVALID;
  }
  if (snapshot.generation == NALLOC_RUN_HEAD_GENERATION_MAX) {
    const uint64_t quarantined =
        nalloc_run_head_pack(NALLOC_RUN_HEAD_QUARANTINED, snapshot.generation,
                             nalloc_owner_token_invalid());
    const nalloc_run_head_result result =
        nalloc_run_head_cas(record, current, quarantined, memory_order_acq_rel,
                            memory_order_acquire);
    return result == NALLOC_RUN_HEAD_OK ? NALLOC_RUN_HEAD_GENERATION_EXHAUSTED
                                        : result;
  }
  const nalloc_run_head_stamp next = {
      .owner = owner,
      .generation = snapshot.generation + UINT32_C(1),
  };
  const uint64_t initializing = nalloc_run_head_pack(
      NALLOC_RUN_HEAD_INITIALIZING, next.generation, next.owner);
  nalloc_run_head_result result =
      nalloc_run_head_cas(record, current, initializing, memory_order_acq_rel,
                          memory_order_acquire);
  if (result != NALLOC_RUN_HEAD_OK) {
    return result;
  }

  record->next_returned = nalloc_page_id_invalid();
  record->usable_size = fields.usable_size;
  record->page_count = fields.page_count;
  record->returned_offset = fields.returned_offset;
  record->numa_node = fields.numa_node;
  record->alignment_shift = fields.alignment_shift;
  record->flags = fields.flags;
  record->reserved = 0U;

  result = nalloc_run_head_cas(
      record, initializing,
      nalloc_run_head_pack(NALLOC_RUN_HEAD_LIVE, next.generation, next.owner),
      memory_order_release, memory_order_relaxed);
  if (result == NALLOC_RUN_HEAD_OK) {
    *stamp = next;
  }
  return result;
}

// State-machine dimensions deliberately retain their compact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_run_head_result nalloc_run_head_stamp_transition(
    nalloc_run_head_record *record, nalloc_run_head_stamp stamp,
    nalloc_run_head_state expected_state, nalloc_run_head_state desired_state,
    memory_order success_order) {
  if (record == NULL || !nalloc_run_head_stamp_is_valid(stamp)) {
    return NALLOC_RUN_HEAD_INVALID;
  }
  const uint64_t expected =
      nalloc_run_head_pack(expected_state, stamp.generation, stamp.owner);
  const uint64_t desired =
      nalloc_run_head_pack(desired_state, stamp.generation, stamp.owner);
  const memory_order failure_order = success_order == memory_order_acq_rel
                                         ? memory_order_acquire
                                         : memory_order_relaxed;
  return nalloc_run_head_cas(record, expected, desired, success_order,
                             failure_order);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_run_head_result
nalloc_run_head_begin_resize(nalloc_run_head_record *record,
                             nalloc_run_head_stamp stamp,
                             nalloc_run_head_fields *old_fields) {
  nalloc_run_head_fields fields;
  if (old_fields == NULL || !nalloc_run_head_fields_read(
                                record, stamp, NALLOC_RUN_HEAD_LIVE, &fields)) {
    return record == NULL || !nalloc_run_head_stamp_is_valid(stamp)
               ? NALLOC_RUN_HEAD_INVALID
               : NALLOC_RUN_HEAD_STATE_MISMATCH;
  }
  const nalloc_run_head_result result = nalloc_run_head_stamp_transition(
      record, stamp, NALLOC_RUN_HEAD_LIVE, NALLOC_RUN_HEAD_INITIALIZING,
      memory_order_acq_rel);
  if (result == NALLOC_RUN_HEAD_OK) {
    *old_fields = fields;
  }
  return result;
}

nalloc_run_head_result
nalloc_run_head_finish_resize(nalloc_run_head_record *record,
                              nalloc_run_head_stamp stamp,
                              nalloc_run_head_fields fields) {
  if (record == NULL || !nalloc_run_head_stamp_is_valid(stamp) ||
      !nalloc_run_head_fields_are_valid(fields) ||
      !nalloc_run_head_snapshot_matches(record, stamp,
                                        NALLOC_RUN_HEAD_INITIALIZING)) {
    return record == NULL || !nalloc_run_head_stamp_is_valid(stamp) ||
                   !nalloc_run_head_fields_are_valid(fields)
               ? NALLOC_RUN_HEAD_INVALID
               : NALLOC_RUN_HEAD_STATE_MISMATCH;
  }
  record->usable_size = fields.usable_size;
  record->page_count = fields.page_count;
  record->returned_offset = fields.returned_offset;
  record->numa_node = fields.numa_node;
  record->alignment_shift = fields.alignment_shift;
  record->flags = fields.flags;
  return nalloc_run_head_stamp_transition(
      record, stamp, NALLOC_RUN_HEAD_INITIALIZING, NALLOC_RUN_HEAD_LIVE,
      memory_order_release);
}

nalloc_run_head_result
nalloc_run_head_abort_resize(nalloc_run_head_record *record,
                             nalloc_run_head_stamp stamp) {
  return nalloc_run_head_stamp_transition(
      record, stamp, NALLOC_RUN_HEAD_INITIALIZING, NALLOC_RUN_HEAD_LIVE,
      memory_order_release);
}

nalloc_run_head_result
nalloc_run_head_begin_return(nalloc_run_head_record *record,
                             nalloc_run_head_stamp stamp) {
  return nalloc_run_head_stamp_transition(record, stamp, NALLOC_RUN_HEAD_LIVE,
                                          NALLOC_RUN_HEAD_RETURNING,
                                          memory_order_acq_rel);
}

nalloc_run_head_result
nalloc_run_head_publish_returned(nalloc_run_head_record *record,
                                 nalloc_run_head_stamp stamp,
                                 nalloc_page_id next_returned) {
  if (!nalloc_run_head_snapshot_matches(record, stamp,
                                        NALLOC_RUN_HEAD_RETURNING)) {
    return record == NULL || !nalloc_run_head_stamp_is_valid(stamp)
               ? NALLOC_RUN_HEAD_INVALID
               : NALLOC_RUN_HEAD_STATE_MISMATCH;
  }
  record->next_returned = next_returned;
  return nalloc_run_head_stamp_transition(
      record, stamp, NALLOC_RUN_HEAD_RETURNING, NALLOC_RUN_HEAD_RETURNED,
      memory_order_release);
}

nalloc_run_head_result
nalloc_run_head_begin_retire(nalloc_run_head_record *record,
                             nalloc_run_head_stamp stamp,
                             nalloc_run_head_state expected_state) {
  if (expected_state != NALLOC_RUN_HEAD_LIVE &&
      expected_state != NALLOC_RUN_HEAD_RETURNED) {
    return NALLOC_RUN_HEAD_INVALID;
  }
  return nalloc_run_head_stamp_transition(record, stamp, expected_state,
                                          NALLOC_RUN_HEAD_RETIRING,
                                          memory_order_acq_rel);
}

nalloc_run_head_result
nalloc_run_head_finish_retire(nalloc_run_head_record *record,
                              nalloc_run_head_stamp stamp) {
  if (record == NULL || !nalloc_run_head_stamp_is_valid(stamp)) {
    return NALLOC_RUN_HEAD_INVALID;
  }
  const uint64_t expected = nalloc_run_head_pack(NALLOC_RUN_HEAD_RETIRING,
                                                 stamp.generation, stamp.owner);
  const uint64_t available =
      nalloc_run_head_pack(NALLOC_RUN_HEAD_AVAILABLE, stamp.generation,
                           nalloc_owner_token_invalid());
  return nalloc_run_head_cas(record, expected, available, memory_order_release,
                             memory_order_relaxed);
}

nalloc_run_head_result
nalloc_run_head_quarantine(nalloc_run_head_record *record,
                           nalloc_run_head_stamp stamp,
                           nalloc_run_head_state expected_state) {
  if (expected_state != NALLOC_RUN_HEAD_INITIALIZING &&
      expected_state != NALLOC_RUN_HEAD_RETURNING &&
      expected_state != NALLOC_RUN_HEAD_RETURNED &&
      expected_state != NALLOC_RUN_HEAD_RETIRING) {
    return NALLOC_RUN_HEAD_INVALID;
  }
  return nalloc_run_head_stamp_transition(record, stamp, expected_state,
                                          NALLOC_RUN_HEAD_QUARANTINED,
                                          memory_order_release);
}

bool nalloc_run_head_snapshot_read(const nalloc_run_head_record *record,
                                   nalloc_run_head_snapshot *snapshot) {
  if (record == NULL || snapshot == NULL) {
    return false;
  }
  const uint64_t raw =
      atomic_load_explicit(&record->word, memory_order_acquire);
  const nalloc_run_head_snapshot decoded = nalloc_run_head_unpack(raw);
  if (!nalloc_run_head_snapshot_is_canonical(decoded)) {
    return false;
  }
  *snapshot = decoded;
  return true;
}

static bool
nalloc_run_head_snapshot_matches(const nalloc_run_head_record *record,
                                 nalloc_run_head_stamp stamp,
                                 nalloc_run_head_state expected_state) {
  if (record == NULL || !nalloc_run_head_stamp_is_valid(stamp)) {
    return false;
  }
  return atomic_load_explicit(&record->word, memory_order_acquire) ==
         nalloc_run_head_pack(expected_state, stamp.generation, stamp.owner);
}

bool nalloc_run_head_fields_read(const nalloc_run_head_record *record,
                                 nalloc_run_head_stamp stamp,
                                 nalloc_run_head_state expected_state,
                                 nalloc_run_head_fields *fields) {
  if (fields == NULL ||
      (expected_state != NALLOC_RUN_HEAD_LIVE &&
       expected_state != NALLOC_RUN_HEAD_RETURNING &&
       expected_state != NALLOC_RUN_HEAD_RETURNED &&
       expected_state != NALLOC_RUN_HEAD_RETIRING) ||
      !nalloc_run_head_snapshot_matches(record, stamp, expected_state)) {
    return false;
  }
  *fields = (nalloc_run_head_fields){
      .usable_size = record->usable_size,
      .page_count = record->page_count,
      .returned_offset = record->returned_offset,
      .numa_node = record->numa_node,
      .alignment_shift = record->alignment_shift,
      .flags = record->flags,
  };
  return nalloc_run_head_fields_are_valid(*fields) && record->reserved == 0U;
}

bool nalloc_run_head_returned_next_read(const nalloc_run_head_record *record,
                                        nalloc_run_head_stamp stamp,
                                        nalloc_page_id *next_returned) {
  if (next_returned == NULL || !nalloc_run_head_snapshot_matches(
                                   record, stamp, NALLOC_RUN_HEAD_RETURNED)) {
    return false;
  }
  *next_returned = record->next_returned;
  return true;
}

bool nalloc_run_head_returned_next_update(nalloc_run_head_record *record,
                                          nalloc_run_head_stamp stamp,
                                          nalloc_page_id next_returned) {
  if (!nalloc_run_head_snapshot_matches(record, stamp,
                                        NALLOC_RUN_HEAD_RETURNED)) {
    return false;
  }
  record->next_returned = next_returned;
  return true;
}

bool nalloc_run_head_is_canonical(const nalloc_run_head_record *record) {
  nalloc_run_head_snapshot snapshot;
  if (!nalloc_run_head_snapshot_read(record, &snapshot)) {
    return false;
  }
  switch (snapshot.state) {
  case NALLOC_RUN_HEAD_LIVE:
  case NALLOC_RUN_HEAD_RETURNING:
  case NALLOC_RUN_HEAD_RETURNED:
  case NALLOC_RUN_HEAD_RETIRING: {
    nalloc_run_head_fields fields;
    return nalloc_run_head_fields_read(
        record, (nalloc_run_head_stamp){snapshot.owner, snapshot.generation},
        snapshot.state, &fields);
  }
  default:
    return true;
  }
}
