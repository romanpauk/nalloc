#include "nalloc/internal/large_head.h"

#include <limits.h>
#include <string.h>

#define NALLOC_LARGE_HEAD_STATE_BITS UINT32_C(3)
#define NALLOC_LARGE_HEAD_STATE_MASK UINT64_C(0x7)
#define NALLOC_LARGE_HEAD_GENERATION_SHIFT NALLOC_LARGE_HEAD_STATE_BITS
#define NALLOC_LARGE_HEAD_GENERATION_MASK                                      \
  ((uint64_t)NALLOC_LARGE_HEAD_GENERATION_MAX                                  \
   << NALLOC_LARGE_HEAD_GENERATION_SHIFT)
#define NALLOC_LARGE_HEAD_COMMITTED_PAGE_MASK                                  \
  (((UINT64_C(1) << NALLOC_LARGE_HEAD_COMMITTED_PAGE_BITS) - UINT64_C(1))      \
   << NALLOC_LARGE_HEAD_COMMITTED_PAGE_SHIFT)
#define NALLOC_LARGE_HEAD_WORD_MASK                                            \
  (NALLOC_LARGE_HEAD_STATE_MASK | NALLOC_LARGE_HEAD_GENERATION_MASK |          \
   NALLOC_LARGE_HEAD_COMMITTED_PAGE_MASK)

_Static_assert(NALLOC_LARGE_HEAD_COMMITTED_PAGE_MAX <=
                   ((UINT32_C(1) << NALLOC_LARGE_HEAD_COMMITTED_PAGE_BITS) -
                    UINT32_C(1)),
               "head word count covers the generated extent ceiling");
_Static_assert(NALLOC_LARGE_HEAD_COMMITTED_PAGE_SHIFT +
                       NALLOC_LARGE_HEAD_COMMITTED_PAGE_BITS <=
                   sizeof(uint64_t) * CHAR_BIT,
               "head word committed-page field fits uint64_t");

static uint64_t nalloc_large_head_pack(nalloc_large_head_state state,
                                       uint32_t generation,
                                       uint32_t committed_pages) {
  return (uint64_t)state |
         ((uint64_t)generation << NALLOC_LARGE_HEAD_GENERATION_SHIFT) |
         ((uint64_t)committed_pages << NALLOC_LARGE_HEAD_COMMITTED_PAGE_SHIFT);
}

static nalloc_large_head_snapshot nalloc_large_head_unpack(uint64_t raw) {
  return (nalloc_large_head_snapshot){
      .raw = raw,
      .generation = (uint32_t)((raw & NALLOC_LARGE_HEAD_GENERATION_MASK) >>
                               NALLOC_LARGE_HEAD_GENERATION_SHIFT),
      .state = (nalloc_large_head_state)(raw & NALLOC_LARGE_HEAD_STATE_MASK),
      .reserved = {0U, 0U, 0U},
  };
}

static bool
nalloc_large_head_snapshot_is_canonical(nalloc_large_head_snapshot snapshot) {
  if ((snapshot.raw & ~NALLOC_LARGE_HEAD_WORD_MASK) != 0U ||
      nalloc_large_head_snapshot_committed_pages(snapshot) >
          NALLOC_LARGE_HEAD_COMMITTED_PAGE_MAX) {
    return false;
  }
  switch (snapshot.state) {
  case NALLOC_LARGE_HEAD_UNINITIALIZED:
    return snapshot.raw == 0U;
  case NALLOC_LARGE_HEAD_AVAILABLE:
  case NALLOC_LARGE_HEAD_INITIALIZING:
  case NALLOC_LARGE_HEAD_LIVE:
  case NALLOC_LARGE_HEAD_RETIRING:
  case NALLOC_LARGE_HEAD_QUARANTINED:
  case NALLOC_LARGE_HEAD_OWNED:
    return snapshot.generation != 0U;
  default:
    return false;
  }
}

static bool nalloc_large_head_stamp_is_valid(nalloc_large_head_stamp stamp) {
  return stamp.generation != 0U && nalloc_large_zone_id_is_valid(stamp.zone) &&
         stamp.zone.value < NALLOC_LARGE_ZONE_COUNT &&
         stamp.reserved[0] == 0U && stamp.reserved[1] == 0U &&
         stamp.reserved[2] == 0U;
}

static bool
nalloc_large_head_physical_is_valid(nalloc_large_zone_id zone,
                                    nalloc_large_head_physical physical) {
  const nalloc_large_zone_record *const zone_record =
      nalloc_large_zone_try_record(zone);
  if (zone_record == NULL || physical.reserved != 0U ||
      physical.numa_node == NALLOC_LARGE_HEAD_NUMA_NODE_INVALID ||
      physical.committed_pages > zone_record->usable_pages ||
      (physical.flags & (uint8_t)~NALLOC_LARGE_HEAD_FLAG_MASK) != 0U) {
    return false;
  }
  const bool committed = physical.committed_pages != 0U;
  return ((physical.flags & NALLOC_LARGE_HEAD_FLAG_COMMITTED) != 0U) ==
             committed &&
         (committed || physical.flags == 0U);
}

static bool
nalloc_large_head_fields_are_valid(nalloc_large_head_fields fields) {
  const nalloc_large_zone_record *const zone_record =
      nalloc_large_zone_try_record(fields.zone);
  if (zone_record == NULL || fields.requested_size == 0U ||
      (size_t)fields.requested_size >
          nalloc_large_zone_usable_bytes(zone_record) ||
      fields.alignment_shift >= sizeof(uintptr_t) * CHAR_BIT ||
      fields.reserved[0] != 0U || fields.reserved[1] != 0U ||
      fields.reserved[2] != 0U) {
    return false;
  }
  const uint32_t expected_pages =
      (fields.requested_size + NALLOC_LARGE_ZONE_PAGE_BYTES - UINT32_C(1)) >>
      NALLOC_LARGE_ZONE_PAGE_SHIFT;
  const uintptr_t alignment = (uintptr_t)1U << fields.alignment_shift;
  const nalloc_large_head_physical physical = {
      .committed_pages = fields.committed_pages,
      .numa_node = fields.numa_node,
      .flags = fields.flags,
      .reserved = 0U,
  };
  return fields.committed_pages >= expected_pages &&
         (fields.flags & NALLOC_LARGE_HEAD_FLAG_COMMITTED) != 0U &&
         nalloc_large_zone_stride_bytes(zone_record) % alignment == 0U &&
         nalloc_large_head_physical_is_valid(fields.zone, physical);
}

static bool nalloc_large_head_record_reserved_is_zero(
    const nalloc_large_head_record *record) {
  for (size_t index = 0U; index < sizeof(record->reserved); ++index) {
    if (record->reserved[index] != 0U) {
      return false;
    }
  }
  return true;
}

static nalloc_owner_token
nalloc_large_head_record_owned_owner(const nalloc_large_head_record *record) {
  return nalloc_owner_token_make(
      (uint32_t)record->reserved[0] |
      ((uint32_t)record->reserved[1] << UINT32_C(8)) |
      ((uint32_t)record->reserved[2] << UINT32_C(16)) |
      ((uint32_t)record->reserved[3] << UINT32_C(24)));
}

static bool nalloc_large_head_record_owned_tail_is_zero(
    const nalloc_large_head_record *record) {
  for (size_t index = 4U; index < sizeof(record->reserved); ++index) {
    if (record->reserved[index] != 0U) {
      return false;
    }
  }
  return true;
}

static bool
nalloc_large_head_record_is_zero(const nalloc_large_head_record *record) {
  return record->requested_size == 0U && record->committed_pages == 0U &&
         record->numa_node == 0U && record->alignment_shift == 0U &&
         record->zone.value == 0U && record->flags == 0U &&
         nalloc_large_head_record_reserved_is_zero(record);
}

static nalloc_large_head_physical
nalloc_large_head_record_physical(const nalloc_large_head_record *record) {
  return (nalloc_large_head_physical){
      .committed_pages = record->committed_pages,
      .numa_node = record->numa_node,
      .flags = record->flags,
      .reserved = 0U,
  };
}

static nalloc_large_head_fields
nalloc_large_head_record_fields(const nalloc_large_head_record *record) {
  return (nalloc_large_head_fields){
      .requested_size = record->requested_size,
      .committed_pages = record->committed_pages,
      .numa_node = record->numa_node,
      .alignment_shift = record->alignment_shift,
      .zone = record->zone,
      .flags = record->flags,
      .reserved = {0U, 0U, 0U},
  };
}

static void
nalloc_large_head_write_available(nalloc_large_head_record *record,
                                  nalloc_large_head_stamp stamp,
                                  nalloc_large_head_physical physical) {
  record->requested_size = 0U;
  record->committed_pages = physical.committed_pages;
  record->numa_node = physical.numa_node;
  record->alignment_shift = 0U;
  record->zone = stamp.zone;
  record->flags = physical.flags;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
}

static void nalloc_large_head_write_live(nalloc_large_head_record *record,
                                         nalloc_large_head_fields fields) {
  record->requested_size = fields.requested_size;
  record->committed_pages = fields.committed_pages;
  record->numa_node = fields.numa_node;
  record->alignment_shift = fields.alignment_shift;
  record->zone = fields.zone;
  record->flags = fields.flags;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
}

static bool nalloc_large_head_owned_fields_are_valid(
    nalloc_large_head_owned_fields fields) {
  const nalloc_large_head_physical physical = {
      .committed_pages = fields.committed_pages,
      .numa_node = fields.numa_node,
      .flags = fields.flags,
      .reserved = 0U,
  };
  return nalloc_owner_token_is_valid(fields.owner) &&
         nalloc_page_id_is_valid(fields.control) &&
         nalloc_large_head_physical_is_valid(fields.zone, physical) &&
         fields.committed_pages != 0U;
}

static nalloc_large_head_owned_fields
nalloc_large_head_record_owned(const nalloc_large_head_record *record) {
  return (nalloc_large_head_owned_fields){
      .owner = nalloc_large_head_record_owned_owner(record),
      .control = nalloc_page_id_make(record->requested_size),
      .committed_pages = record->committed_pages,
      .numa_node = record->numa_node,
      .zone = record->zone,
      .flags = record->flags,
  };
}

static void
nalloc_large_head_write_owned(nalloc_large_head_record *record,
                              nalloc_large_head_owned_fields fields) {
  record->requested_size = fields.control.value;
  record->committed_pages = fields.committed_pages;
  record->numa_node = fields.numa_node;
  record->alignment_shift = 0U;
  record->zone = fields.zone;
  record->flags = fields.flags;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
  record->reserved[0] = (uint8_t)fields.owner.value;
  record->reserved[1] = (uint8_t)(fields.owner.value >> UINT32_C(8));
  record->reserved[2] = (uint8_t)(fields.owner.value >> UINT32_C(16));
  record->reserved[3] = (uint8_t)(fields.owner.value >> UINT32_C(24));
}

bool nalloc_large_head_initialize(nalloc_large_head_record *record) {
  if (record == NULL) {
    return false;
  }
  atomic_init(&record->word, UINT64_C(0));
  record->requested_size = 0U;
  record->committed_pages = 0U;
  record->numa_node = 0U;
  record->alignment_shift = 0U;
  record->zone = nalloc_large_zone_id_make(0U);
  record->flags = 0U;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
  return true;
}

bool nalloc_large_head_array_initialize(nalloc_large_head_record *records,
                                        size_t record_count) {
  if (records == NULL || record_count == 0U) {
    return false;
  }
  for (size_t index = 0U; index < record_count; ++index) {
    (void)nalloc_large_head_initialize(&records[index]);
  }
  return true;
}

bool nalloc_large_head_atomic_is_lock_free(
    const nalloc_large_head_record *record) {
  return record != NULL && atomic_is_lock_free(&record->word);
}

static nalloc_large_head_result
nalloc_large_head_classify_actual(uint64_t raw) {
  return nalloc_large_head_snapshot_is_canonical(nalloc_large_head_unpack(raw))
             ? NALLOC_LARGE_HEAD_STATE_MISMATCH
             : NALLOC_LARGE_HEAD_INVALID;
}

// Atomic transition dimensions deliberately retain their exact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_large_head_result
nalloc_large_head_cas(nalloc_large_head_record *record, uint64_t expected,
                      uint64_t desired, memory_order success_order,
                      memory_order failure_order) {
  uint64_t actual = expected;
  if (atomic_compare_exchange_strong_explicit(&record->word, &actual, desired,
                                              success_order, failure_order)) {
    return NALLOC_LARGE_HEAD_OK;
  }
  return nalloc_large_head_classify_actual(actual);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static bool
nalloc_large_head_stamp_snapshot(const nalloc_large_head_record *record,
                                 nalloc_large_head_stamp stamp,
                                 nalloc_large_head_state expected_state,
                                 nalloc_large_head_snapshot *snapshot) {
  if (record == NULL || !nalloc_large_head_stamp_is_valid(stamp) ||
      snapshot == NULL) {
    return false;
  }
  const nalloc_large_head_snapshot current = nalloc_large_head_unpack(
      atomic_load_explicit(&record->word, memory_order_acquire));
  if (!nalloc_large_head_snapshot_is_canonical(current) ||
      current.state != expected_state ||
      current.generation != stamp.generation) {
    return false;
  }
  *snapshot = current;
  return true;
}

nalloc_large_head_result nalloc_large_head_begin_activate(
    nalloc_large_head_record *record, nalloc_large_zone_id zone,
    nalloc_large_head_physical *prior, nalloc_large_head_stamp *stamp) {
  const nalloc_large_zone_record *const zone_record =
      nalloc_large_zone_try_record(zone);
  if (record == NULL || prior == NULL || stamp == NULL || zone_record == NULL) {
    return NALLOC_LARGE_HEAD_INVALID;
  }
  const uint64_t current =
      atomic_load_explicit(&record->word, memory_order_acquire);
  const nalloc_large_head_snapshot snapshot = nalloc_large_head_unpack(current);
  if (!nalloc_large_head_snapshot_is_canonical(snapshot) ||
      (snapshot.state != NALLOC_LARGE_HEAD_UNINITIALIZED &&
       snapshot.state != NALLOC_LARGE_HEAD_AVAILABLE)) {
    return nalloc_large_head_snapshot_is_canonical(snapshot)
               ? NALLOC_LARGE_HEAD_STATE_MISMATCH
               : NALLOC_LARGE_HEAD_INVALID;
  }
  if (snapshot.generation == NALLOC_LARGE_HEAD_GENERATION_MAX) {
    const nalloc_large_head_result result = nalloc_large_head_cas(
        record, current,
        nalloc_large_head_pack(
            NALLOC_LARGE_HEAD_QUARANTINED, snapshot.generation,
            nalloc_large_head_snapshot_committed_pages(snapshot)),
        memory_order_acq_rel, memory_order_acquire);
    return result == NALLOC_LARGE_HEAD_OK
               ? NALLOC_LARGE_HEAD_GENERATION_EXHAUSTED
               : result;
  }
  const nalloc_large_head_stamp next = {
      .generation = snapshot.generation + UINT32_C(1),
      .zone = zone,
      .reserved = {0U, 0U, 0U},
  };
  const uint32_t retained_pages =
      nalloc_large_head_snapshot_committed_pages(snapshot);
  const uint64_t initializing = nalloc_large_head_pack(
      NALLOC_LARGE_HEAD_INITIALIZING, next.generation, retained_pages);
  const nalloc_large_head_result result =
      nalloc_large_head_cas(record, current, initializing, memory_order_acq_rel,
                            memory_order_acquire);
  if (result != NALLOC_LARGE_HEAD_OK) {
    return result;
  }
  nalloc_large_head_physical retained = {0U, 0U, 0U, 0U};
  bool initial_fields_are_valid = nalloc_large_head_record_is_zero(record);
  if (snapshot.state == NALLOC_LARGE_HEAD_AVAILABLE) {
    retained = nalloc_large_head_record_physical(record);
    initial_fields_are_valid =
        record->requested_size == 0U && record->alignment_shift == 0U &&
        record->zone.value == zone.value &&
        retained.committed_pages == retained_pages &&
        nalloc_large_head_record_reserved_is_zero(record) &&
        nalloc_large_head_physical_is_valid(zone, retained);
  }
  if (!initial_fields_are_valid) {
    (void)nalloc_large_head_cas(
        record, initializing,
        nalloc_large_head_pack(NALLOC_LARGE_HEAD_QUARANTINED, next.generation,
                               zone_record->usable_pages),
        memory_order_release, memory_order_relaxed);
    return NALLOC_LARGE_HEAD_INVALID;
  }
  *prior = retained;
  *stamp = next;
  return NALLOC_LARGE_HEAD_OK;
}

nalloc_large_head_result
nalloc_large_head_publish_live(nalloc_large_head_record *record,
                               nalloc_large_head_stamp stamp,
                               nalloc_large_head_fields fields) {
  const bool stamp_is_valid = nalloc_large_head_stamp_is_valid(stamp);
  const bool fields_are_valid = nalloc_large_head_fields_are_valid(fields);
  nalloc_large_head_snapshot initializing;
  if (record == NULL || !stamp_is_valid || !fields_are_valid ||
      fields.zone.value != stamp.zone.value ||
      !nalloc_large_head_stamp_snapshot(
          record, stamp, NALLOC_LARGE_HEAD_INITIALIZING, &initializing)) {
    return record == NULL || !stamp_is_valid || !fields_are_valid ||
                   fields.zone.value != stamp.zone.value
               ? NALLOC_LARGE_HEAD_INVALID
               : NALLOC_LARGE_HEAD_STATE_MISMATCH;
  }
  nalloc_large_head_write_live(record, fields);
  return nalloc_large_head_cas(record, initializing.raw,
                               nalloc_large_head_pack(NALLOC_LARGE_HEAD_LIVE,
                                                      stamp.generation,
                                                      fields.committed_pages),
                               memory_order_release, memory_order_relaxed);
}

static nalloc_large_head_result
nalloc_large_head_publish_available(nalloc_large_head_record *record,
                                    nalloc_large_head_stamp stamp,
                                    nalloc_large_head_physical physical,
                                    nalloc_large_head_state expected_state) {
  const bool stamp_is_valid = nalloc_large_head_stamp_is_valid(stamp);
  const bool physical_is_valid =
      nalloc_large_head_physical_is_valid(stamp.zone, physical);
  nalloc_large_head_snapshot current;
  if (record == NULL || !stamp_is_valid || !physical_is_valid ||
      !nalloc_large_head_stamp_snapshot(record, stamp, expected_state,
                                        &current)) {
    return record == NULL || !stamp_is_valid || !physical_is_valid
               ? NALLOC_LARGE_HEAD_INVALID
               : NALLOC_LARGE_HEAD_STATE_MISMATCH;
  }
  nalloc_large_head_write_available(record, stamp, physical);
  return nalloc_large_head_cas(
      record, current.raw,
      nalloc_large_head_pack(NALLOC_LARGE_HEAD_AVAILABLE, stamp.generation,
                             physical.committed_pages),
      memory_order_release, memory_order_relaxed);
}

nalloc_large_head_result
nalloc_large_head_abort_activate(nalloc_large_head_record *record,
                                 nalloc_large_head_stamp stamp,
                                 nalloc_large_head_physical physical) {
  return nalloc_large_head_publish_available(record, stamp, physical,
                                             NALLOC_LARGE_HEAD_INITIALIZING);
}

nalloc_large_head_result
nalloc_large_head_publish_owned(nalloc_large_head_record *record,
                                nalloc_large_head_stamp stamp,
                                nalloc_large_head_owned_fields fields) {
  const bool stamp_is_valid = nalloc_large_head_stamp_is_valid(stamp);
  const bool fields_are_valid =
      nalloc_large_head_owned_fields_are_valid(fields);
  nalloc_large_head_snapshot initializing;
  if (record == NULL || !stamp_is_valid || !fields_are_valid ||
      fields.zone.value != stamp.zone.value ||
      !nalloc_large_head_stamp_snapshot(
          record, stamp, NALLOC_LARGE_HEAD_INITIALIZING, &initializing)) {
    return record == NULL || !stamp_is_valid || !fields_are_valid ||
                   fields.zone.value != stamp.zone.value
               ? NALLOC_LARGE_HEAD_INVALID
               : NALLOC_LARGE_HEAD_STATE_MISMATCH;
  }
  nalloc_large_head_write_owned(record, fields);
  return nalloc_large_head_cas(record, initializing.raw,
                               nalloc_large_head_pack(NALLOC_LARGE_HEAD_OWNED,
                                                      stamp.generation,
                                                      fields.committed_pages),
                               memory_order_release, memory_order_relaxed);
}

bool nalloc_large_head_owned_fields_read(
    const nalloc_large_head_record *record,
    nalloc_large_head_snapshot expected_snapshot,
    nalloc_large_head_owned_fields *fields) {
  if (record == NULL || fields == NULL ||
      expected_snapshot.state != NALLOC_LARGE_HEAD_OWNED ||
      atomic_load_explicit(&record->word, memory_order_acquire) !=
          expected_snapshot.raw) {
    return false;
  }
  const nalloc_large_head_owned_fields candidate =
      nalloc_large_head_record_owned(record);
  if (record->alignment_shift != 0U ||
      !nalloc_large_head_record_owned_tail_is_zero(record) ||
      !nalloc_large_head_owned_fields_are_valid(candidate) ||
      candidate.committed_pages !=
          nalloc_large_head_snapshot_committed_pages(expected_snapshot)) {
    return false;
  }
  *fields = candidate;
  return true;
}

nalloc_large_head_result
nalloc_large_head_begin_retire_owned(nalloc_large_head_record *record,
                                     nalloc_large_head_owned_fields *fields,
                                     nalloc_large_head_stamp *stamp) {
  if (record == NULL || fields == NULL || stamp == NULL) {
    return NALLOC_LARGE_HEAD_INVALID;
  }
  const uint64_t current =
      atomic_load_explicit(&record->word, memory_order_acquire);
  const nalloc_large_head_snapshot snapshot = nalloc_large_head_unpack(current);
  if (!nalloc_large_head_snapshot_is_canonical(snapshot) ||
      snapshot.state != NALLOC_LARGE_HEAD_OWNED) {
    return nalloc_large_head_snapshot_is_canonical(snapshot)
               ? NALLOC_LARGE_HEAD_STATE_MISMATCH
               : NALLOC_LARGE_HEAD_INVALID;
  }
  const uint64_t retiring = nalloc_large_head_pack(
      NALLOC_LARGE_HEAD_RETIRING, snapshot.generation,
      nalloc_large_head_snapshot_committed_pages(snapshot));
  const nalloc_large_head_result result = nalloc_large_head_cas(
      record, current, retiring, memory_order_acq_rel, memory_order_acquire);
  if (result != NALLOC_LARGE_HEAD_OK) {
    return result;
  }
  const nalloc_large_head_owned_fields observed =
      nalloc_large_head_record_owned(record);
  if (record->alignment_shift != 0U ||
      !nalloc_large_head_record_owned_tail_is_zero(record) ||
      !nalloc_large_head_owned_fields_are_valid(observed) ||
      observed.committed_pages !=
          nalloc_large_head_snapshot_committed_pages(snapshot)) {
    (void)nalloc_large_head_cas(
        record, retiring,
        nalloc_large_head_pack(
            NALLOC_LARGE_HEAD_QUARANTINED, snapshot.generation,
            nalloc_large_head_snapshot_committed_pages(snapshot)),
        memory_order_release, memory_order_relaxed);
    return NALLOC_LARGE_HEAD_INVALID;
  }
  *fields = observed;
  *stamp = (nalloc_large_head_stamp){
      .generation = snapshot.generation,
      .zone = observed.zone,
      .reserved = {0U, 0U, 0U},
  };
  return NALLOC_LARGE_HEAD_OK;
}

nalloc_large_head_result
nalloc_large_head_begin_retire(nalloc_large_head_record *record,
                               nalloc_large_head_fields *fields,
                               nalloc_large_head_stamp *stamp) {
  if (record == NULL || fields == NULL || stamp == NULL) {
    return NALLOC_LARGE_HEAD_INVALID;
  }
  const uint64_t current =
      atomic_load_explicit(&record->word, memory_order_acquire);
  const nalloc_large_head_snapshot snapshot = nalloc_large_head_unpack(current);
  if (!nalloc_large_head_snapshot_is_canonical(snapshot) ||
      snapshot.state != NALLOC_LARGE_HEAD_LIVE) {
    return nalloc_large_head_snapshot_is_canonical(snapshot)
               ? NALLOC_LARGE_HEAD_STATE_MISMATCH
               : NALLOC_LARGE_HEAD_INVALID;
  }
  const uint64_t retiring = nalloc_large_head_pack(
      NALLOC_LARGE_HEAD_RETIRING, snapshot.generation,
      nalloc_large_head_snapshot_committed_pages(snapshot));
  const nalloc_large_head_result result = nalloc_large_head_cas(
      record, current, retiring, memory_order_acq_rel, memory_order_acquire);
  if (result != NALLOC_LARGE_HEAD_OK) {
    return result;
  }
  const nalloc_large_head_fields observed =
      nalloc_large_head_record_fields(record);
  if (!nalloc_large_head_fields_are_valid(observed) ||
      !nalloc_large_head_record_reserved_is_zero(record) ||
      observed.committed_pages !=
          nalloc_large_head_snapshot_committed_pages(snapshot)) {
    (void)nalloc_large_head_cas(
        record, retiring,
        nalloc_large_head_pack(
            NALLOC_LARGE_HEAD_QUARANTINED, snapshot.generation,
            nalloc_large_head_snapshot_committed_pages(snapshot)),
        memory_order_release, memory_order_relaxed);
    return NALLOC_LARGE_HEAD_INVALID;
  }
  *fields = observed;
  *stamp = (nalloc_large_head_stamp){
      .generation = snapshot.generation,
      .zone = observed.zone,
      .reserved = {0U, 0U, 0U},
  };
  return NALLOC_LARGE_HEAD_OK;
}

nalloc_large_head_result
nalloc_large_head_finish_retire(nalloc_large_head_record *record,
                                nalloc_large_head_stamp stamp,
                                nalloc_large_head_physical physical) {
  return nalloc_large_head_publish_available(record, stamp, physical,
                                             NALLOC_LARGE_HEAD_RETIRING);
}

nalloc_large_head_result
nalloc_large_head_quarantine(nalloc_large_head_record *record,
                             nalloc_large_head_stamp stamp,
                             nalloc_large_head_state expected_state) {
  if (record == NULL || !nalloc_large_head_stamp_is_valid(stamp) ||
      (expected_state != NALLOC_LARGE_HEAD_INITIALIZING &&
       expected_state != NALLOC_LARGE_HEAD_RETIRING &&
       expected_state != NALLOC_LARGE_HEAD_AVAILABLE)) {
    return NALLOC_LARGE_HEAD_INVALID;
  }
  nalloc_large_head_snapshot current;
  if (!nalloc_large_head_stamp_snapshot(record, stamp, expected_state,
                                        &current)) {
    return NALLOC_LARGE_HEAD_STATE_MISMATCH;
  }
  const nalloc_large_zone_record *const zone_record =
      nalloc_large_zone_record_for(stamp.zone);
  const uint32_t committed_pages =
      expected_state == NALLOC_LARGE_HEAD_AVAILABLE
          ? nalloc_large_head_snapshot_committed_pages(current)
          : zone_record->usable_pages;
  return nalloc_large_head_cas(
      record, current.raw,
      nalloc_large_head_pack(NALLOC_LARGE_HEAD_QUARANTINED, stamp.generation,
                             committed_pages),
      memory_order_release, memory_order_relaxed);
}

bool nalloc_large_head_snapshot_read(const nalloc_large_head_record *record,
                                     nalloc_large_head_snapshot *snapshot) {
  if (record == NULL || snapshot == NULL) {
    return false;
  }
  const nalloc_large_head_snapshot decoded = nalloc_large_head_unpack(
      atomic_load_explicit(&record->word, memory_order_acquire));
  if (!nalloc_large_head_snapshot_is_canonical(decoded)) {
    return false;
  }
  *snapshot = decoded;
  return true;
}

bool nalloc_large_head_fields_read(const nalloc_large_head_record *record,
                                   nalloc_large_head_snapshot expected_snapshot,
                                   nalloc_large_head_fields *fields) {
  if (record == NULL || fields == NULL ||
      expected_snapshot.state != NALLOC_LARGE_HEAD_LIVE ||
      atomic_load_explicit(&record->word, memory_order_acquire) !=
          expected_snapshot.raw) {
    return false;
  }
  *fields = nalloc_large_head_record_fields(record);
  return nalloc_large_head_fields_are_valid(*fields) &&
         fields->committed_pages ==
             nalloc_large_head_snapshot_committed_pages(expected_snapshot) &&
         nalloc_large_head_record_reserved_is_zero(record);
}

bool nalloc_large_head_physical_read(
    const nalloc_large_head_record *record,
    nalloc_large_head_snapshot expected_snapshot,
    nalloc_large_head_physical *physical) {
  if (record == NULL || physical == NULL ||
      expected_snapshot.state != NALLOC_LARGE_HEAD_AVAILABLE ||
      atomic_load_explicit(&record->word, memory_order_acquire) !=
          expected_snapshot.raw) {
    return false;
  }
  const nalloc_large_head_physical candidate =
      nalloc_large_head_record_physical(record);
  if (record->requested_size != 0U || record->alignment_shift != 0U ||
      !nalloc_large_head_record_reserved_is_zero(record) ||
      !nalloc_large_head_physical_is_valid(record->zone, candidate) ||
      candidate.committed_pages !=
          nalloc_large_head_snapshot_committed_pages(expected_snapshot)) {
    return false;
  }
  *physical = candidate;
  return true;
}

static bool nalloc_large_head_available_is_canonical(
    const nalloc_large_head_record *record) {
  return record->requested_size == 0U && record->alignment_shift == 0U &&
         nalloc_large_head_record_reserved_is_zero(record) &&
         nalloc_large_head_physical_is_valid(
             record->zone, nalloc_large_head_record_physical(record));
}

static bool
nalloc_large_head_owned_is_canonical(const nalloc_large_head_record *record) {
  return record->alignment_shift == 0U &&
         nalloc_large_head_record_owned_tail_is_zero(record) &&
         nalloc_large_head_owned_fields_are_valid(
             nalloc_large_head_record_owned(record));
}

bool nalloc_large_head_is_canonical(const nalloc_large_head_record *record) {
  nalloc_large_head_snapshot snapshot;
  if (!nalloc_large_head_snapshot_read(record, &snapshot)) {
    return false;
  }
  switch (snapshot.state) {
  case NALLOC_LARGE_HEAD_UNINITIALIZED:
    return nalloc_large_head_record_is_zero(record);
  case NALLOC_LARGE_HEAD_AVAILABLE:
    return nalloc_large_head_available_is_canonical(record) &&
           record->committed_pages ==
               nalloc_large_head_snapshot_committed_pages(snapshot);
  case NALLOC_LARGE_HEAD_INITIALIZING:
    return (nalloc_large_head_record_is_zero(record) ||
            nalloc_large_head_available_is_canonical(record)) &&
           record->committed_pages ==
               nalloc_large_head_snapshot_committed_pages(snapshot);
  case NALLOC_LARGE_HEAD_LIVE:
    return nalloc_large_head_record_reserved_is_zero(record) &&
           record->committed_pages ==
               nalloc_large_head_snapshot_committed_pages(snapshot) &&
           nalloc_large_head_fields_are_valid(
               nalloc_large_head_record_fields(record));
  case NALLOC_LARGE_HEAD_RETIRING:
    return record->committed_pages ==
               nalloc_large_head_snapshot_committed_pages(snapshot) &&
           ((nalloc_large_head_record_reserved_is_zero(record) &&
             nalloc_large_head_fields_are_valid(
                 nalloc_large_head_record_fields(record))) ||
            nalloc_large_head_owned_is_canonical(record));
  case NALLOC_LARGE_HEAD_OWNED:
    return nalloc_large_head_owned_is_canonical(record) &&
           record->committed_pages ==
               nalloc_large_head_snapshot_committed_pages(snapshot);
  case NALLOC_LARGE_HEAD_QUARANTINED:
    return nalloc_large_head_record_reserved_is_zero(record) ||
           nalloc_large_head_record_owned_tail_is_zero(record);
  default:
    return false;
  }
}
