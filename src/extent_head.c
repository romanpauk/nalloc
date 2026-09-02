#include "nalloc/internal/extent_head.h"

#include <limits.h>
#include <string.h>

#define NALLOC_EXTENT_HEAD_STATE_BITS UINT32_C(3)
#define NALLOC_EXTENT_HEAD_STATE_MASK UINT64_C(0x7)
#define NALLOC_EXTENT_HEAD_GENERATION_SHIFT NALLOC_EXTENT_HEAD_STATE_BITS
#define NALLOC_EXTENT_HEAD_GENERATION_MASK                                     \
  ((uint64_t)NALLOC_EXTENT_HEAD_GENERATION_MAX                                 \
   << NALLOC_EXTENT_HEAD_GENERATION_SHIFT)
#define NALLOC_EXTENT_HEAD_COMMITTED_PAGE_MASK                                 \
  (((UINT64_C(1) << NALLOC_EXTENT_HEAD_COMMITTED_PAGE_BITS) - UINT64_C(1))     \
   << NALLOC_EXTENT_HEAD_COMMITTED_PAGE_SHIFT)
#define NALLOC_EXTENT_HEAD_WORD_MASK                                           \
  (NALLOC_EXTENT_HEAD_STATE_MASK | NALLOC_EXTENT_HEAD_GENERATION_MASK |        \
   NALLOC_EXTENT_HEAD_COMMITTED_PAGE_MASK)

_Static_assert(NALLOC_EXTENT_HEAD_COMMITTED_PAGE_MAX <=
                   ((UINT32_C(1) << NALLOC_EXTENT_HEAD_COMMITTED_PAGE_BITS) -
                    UINT32_C(1)),
               "head word count covers the generated extent ceiling");
_Static_assert(NALLOC_EXTENT_HEAD_COMMITTED_PAGE_SHIFT +
                       NALLOC_EXTENT_HEAD_COMMITTED_PAGE_BITS <=
                   sizeof(uint64_t) * CHAR_BIT,
               "head word committed-page field fits uint64_t");

static uint64_t nalloc_extent_head_pack(nalloc_extent_head_state state,
                                        uint32_t generation,
                                        uint32_t committed_pages) {
  return (uint64_t)state |
         ((uint64_t)generation << NALLOC_EXTENT_HEAD_GENERATION_SHIFT) |
         ((uint64_t)committed_pages << NALLOC_EXTENT_HEAD_COMMITTED_PAGE_SHIFT);
}

static nalloc_extent_head_snapshot nalloc_extent_head_unpack(uint64_t raw) {
  return (nalloc_extent_head_snapshot){
      .raw = raw,
      .generation = (uint32_t)((raw & NALLOC_EXTENT_HEAD_GENERATION_MASK) >>
                               NALLOC_EXTENT_HEAD_GENERATION_SHIFT),
      .state = (nalloc_extent_head_state)(raw & NALLOC_EXTENT_HEAD_STATE_MASK),
      .reserved = {0U, 0U, 0U},
  };
}

static bool
nalloc_extent_head_snapshot_is_canonical(nalloc_extent_head_snapshot snapshot) {
  if ((snapshot.raw & ~NALLOC_EXTENT_HEAD_WORD_MASK) != 0U ||
      nalloc_extent_head_snapshot_committed_pages(snapshot) >
          NALLOC_EXTENT_HEAD_COMMITTED_PAGE_MAX) {
    return false;
  }
  switch (snapshot.state) {
  case NALLOC_EXTENT_HEAD_UNINITIALIZED:
    return snapshot.raw == 0U;
  case NALLOC_EXTENT_HEAD_AVAILABLE:
  case NALLOC_EXTENT_HEAD_INITIALIZING:
  case NALLOC_EXTENT_HEAD_LIVE:
  case NALLOC_EXTENT_HEAD_RETIRING:
  case NALLOC_EXTENT_HEAD_QUARANTINED:
  case NALLOC_EXTENT_HEAD_OWNED:
    return snapshot.generation != 0U;
  default:
    return false;
  }
}

static bool nalloc_extent_head_stamp_is_valid(nalloc_extent_head_stamp stamp) {
  return stamp.generation != 0U &&
         nalloc_extent_class_id_is_valid(stamp.extent_class) &&
         stamp.extent_class.value < NALLOC_EXTENT_CLASS_COUNT &&
         stamp.reserved[0] == 0U && stamp.reserved[1] == 0U &&
         stamp.reserved[2] == 0U;
}

static bool
nalloc_extent_head_physical_is_valid(nalloc_extent_class_id extent_class,
                                     nalloc_extent_head_physical physical) {
  const nalloc_extent_class_record *const class_record =
      nalloc_extent_class_try_record(extent_class);
  if (class_record == NULL || physical.reserved != 0U ||
      physical.numa_node == NALLOC_EXTENT_HEAD_NUMA_NODE_INVALID ||
      physical.committed_pages > class_record->usable_pages ||
      (physical.flags & (uint8_t)~NALLOC_EXTENT_HEAD_FLAG_MASK) != 0U) {
    return false;
  }
  const bool committed = physical.committed_pages != 0U;
  return ((physical.flags & NALLOC_EXTENT_HEAD_FLAG_COMMITTED) != 0U) ==
             committed &&
         (committed || physical.flags == 0U);
}

static bool
nalloc_extent_head_fields_are_valid(nalloc_extent_head_fields fields) {
  const nalloc_extent_class_record *const class_record =
      nalloc_extent_class_try_record(fields.extent_class);
  if (class_record == NULL || fields.requested_size == 0U ||
      (size_t)fields.requested_size >
          nalloc_extent_class_usable_bytes(class_record) ||
      fields.alignment_shift >= sizeof(uintptr_t) * CHAR_BIT ||
      fields.reserved[0] != 0U || fields.reserved[1] != 0U ||
      fields.reserved[2] != 0U) {
    return false;
  }
  const uint32_t expected_pages =
      (fields.requested_size + NALLOC_EXTENT_PAGE_BYTES - UINT32_C(1)) >>
      NALLOC_EXTENT_PAGE_SHIFT;
  const uintptr_t alignment = (uintptr_t)1U << fields.alignment_shift;
  const nalloc_extent_head_physical physical = {
      .committed_pages = fields.committed_pages,
      .numa_node = fields.numa_node,
      .flags = fields.flags,
      .reserved = 0U,
  };
  return fields.committed_pages >= expected_pages &&
         (fields.flags & NALLOC_EXTENT_HEAD_FLAG_COMMITTED) != 0U &&
         nalloc_extent_class_stride_bytes(class_record) % alignment == 0U &&
         nalloc_extent_head_physical_is_valid(fields.extent_class, physical);
}

static bool nalloc_extent_head_record_reserved_is_zero(
    const nalloc_extent_head_record *record) {
  for (size_t index = 0U; index < sizeof(record->reserved); ++index) {
    if (record->reserved[index] != 0U) {
      return false;
    }
  }
  return true;
}

static nalloc_owner_token
nalloc_extent_head_record_owned_owner(const nalloc_extent_head_record *record) {
  return nalloc_owner_token_make(
      (uint32_t)record->reserved[0] |
      ((uint32_t)record->reserved[1] << UINT32_C(8)) |
      ((uint32_t)record->reserved[2] << UINT32_C(16)) |
      ((uint32_t)record->reserved[3] << UINT32_C(24)));
}

static bool nalloc_extent_head_record_owned_tail_is_zero(
    const nalloc_extent_head_record *record) {
  for (size_t index = 4U; index < sizeof(record->reserved); ++index) {
    if (record->reserved[index] != 0U) {
      return false;
    }
  }
  return true;
}

static bool
nalloc_extent_head_record_is_zero(const nalloc_extent_head_record *record) {
  return record->requested_size == 0U && record->committed_pages == 0U &&
         record->numa_node == 0U && record->alignment_shift == 0U &&
         record->extent_class.value == 0U && record->flags == 0U &&
         nalloc_extent_head_record_reserved_is_zero(record);
}

static nalloc_extent_head_physical
nalloc_extent_head_record_physical(const nalloc_extent_head_record *record) {
  return (nalloc_extent_head_physical){
      .committed_pages = record->committed_pages,
      .numa_node = record->numa_node,
      .flags = record->flags,
      .reserved = 0U,
  };
}

static nalloc_extent_head_fields
nalloc_extent_head_record_fields(const nalloc_extent_head_record *record) {
  return (nalloc_extent_head_fields){
      .requested_size = record->requested_size,
      .committed_pages = record->committed_pages,
      .numa_node = record->numa_node,
      .alignment_shift = record->alignment_shift,
      .extent_class = record->extent_class,
      .flags = record->flags,
      .reserved = {0U, 0U, 0U},
  };
}

static void
nalloc_extent_head_write_available(nalloc_extent_head_record *record,
                                   nalloc_extent_head_stamp stamp,
                                   nalloc_extent_head_physical physical) {
  record->requested_size = 0U;
  record->committed_pages = physical.committed_pages;
  record->numa_node = physical.numa_node;
  record->alignment_shift = 0U;
  record->extent_class = stamp.extent_class;
  record->flags = physical.flags;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
}

static void nalloc_extent_head_write_live(nalloc_extent_head_record *record,
                                          nalloc_extent_head_fields fields) {
  record->requested_size = fields.requested_size;
  record->committed_pages = fields.committed_pages;
  record->numa_node = fields.numa_node;
  record->alignment_shift = fields.alignment_shift;
  record->extent_class = fields.extent_class;
  record->flags = fields.flags;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
}

static bool nalloc_extent_head_owned_fields_are_valid(
    nalloc_extent_head_owned_fields fields) {
  const nalloc_extent_head_physical physical = {
      .committed_pages = fields.committed_pages,
      .numa_node = fields.numa_node,
      .flags = fields.flags,
      .reserved = 0U,
  };
  return nalloc_owner_token_is_valid(fields.owner) &&
         nalloc_page_id_is_valid(fields.control) &&
         nalloc_extent_head_physical_is_valid(fields.extent_class, physical) &&
         fields.committed_pages != 0U;
}

static nalloc_extent_head_owned_fields
nalloc_extent_head_record_owned(const nalloc_extent_head_record *record) {
  return (nalloc_extent_head_owned_fields){
      .owner = nalloc_extent_head_record_owned_owner(record),
      .control = nalloc_page_id_make(record->requested_size),
      .committed_pages = record->committed_pages,
      .numa_node = record->numa_node,
      .extent_class = record->extent_class,
      .flags = record->flags,
  };
}

static void
nalloc_extent_head_write_owned(nalloc_extent_head_record *record,
                               nalloc_extent_head_owned_fields fields) {
  record->requested_size = fields.control.value;
  record->committed_pages = fields.committed_pages;
  record->numa_node = fields.numa_node;
  record->alignment_shift = 0U;
  record->extent_class = fields.extent_class;
  record->flags = fields.flags;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
  record->reserved[0] = (uint8_t)fields.owner.value;
  record->reserved[1] = (uint8_t)(fields.owner.value >> UINT32_C(8));
  record->reserved[2] = (uint8_t)(fields.owner.value >> UINT32_C(16));
  record->reserved[3] = (uint8_t)(fields.owner.value >> UINT32_C(24));
}

bool nalloc_extent_head_initialize(nalloc_extent_head_record *record) {
  if (record == NULL) {
    return false;
  }
  atomic_init(&record->word, UINT64_C(0));
  record->requested_size = 0U;
  record->committed_pages = 0U;
  record->numa_node = 0U;
  record->alignment_shift = 0U;
  record->extent_class = nalloc_extent_class_id_make(0U);
  record->flags = 0U;
  (void)memset(record->reserved, 0, sizeof(record->reserved));
  return true;
}

bool nalloc_extent_head_array_initialize(nalloc_extent_head_record *records,
                                         size_t record_count) {
  if (records == NULL || record_count == 0U) {
    return false;
  }
  for (size_t index = 0U; index < record_count; ++index) {
    (void)nalloc_extent_head_initialize(&records[index]);
  }
  return true;
}

bool nalloc_extent_head_atomic_is_lock_free(
    const nalloc_extent_head_record *record) {
  return record != NULL && atomic_is_lock_free(&record->word);
}

static nalloc_extent_head_outcome
nalloc_extent_head_classify_actual(uint64_t raw) {
  return nalloc_extent_head_snapshot_is_canonical(
             nalloc_extent_head_unpack(raw))
             ? NALLOC_EXTENT_HEAD_STATE_MISMATCH
             : NALLOC_EXTENT_HEAD_INVALID;
}

// Atomic transition dimensions deliberately retain their exact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_extent_head_outcome
nalloc_extent_head_cas(nalloc_extent_head_record *record, uint64_t expected,
                       uint64_t desired, memory_order success_order,
                       memory_order failure_order) {
  uint64_t actual = expected;
  if (atomic_compare_exchange_strong_explicit(&record->word, &actual, desired,
                                              success_order, failure_order)) {
    return NALLOC_EXTENT_HEAD_OK;
  }
  return nalloc_extent_head_classify_actual(actual);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static bool
nalloc_extent_head_stamp_snapshot(const nalloc_extent_head_record *record,
                                  nalloc_extent_head_stamp stamp,
                                  nalloc_extent_head_state expected_state,
                                  nalloc_extent_head_snapshot *snapshot) {
  if (record == NULL || !nalloc_extent_head_stamp_is_valid(stamp) ||
      snapshot == NULL) {
    return false;
  }
  const nalloc_extent_head_snapshot observed = nalloc_extent_head_unpack(
      atomic_load_explicit(&record->word, memory_order_acquire));
  if (!nalloc_extent_head_snapshot_is_canonical(observed) ||
      observed.state != expected_state ||
      observed.generation != stamp.generation) {
    return false;
  }
  *snapshot = observed;
  return true;
}

nalloc_extent_head_outcome nalloc_extent_head_claim(
    nalloc_extent_head_record *record, nalloc_extent_class_id extent_class,
    nalloc_extent_head_physical *prior, nalloc_extent_head_stamp *stamp) {
  const nalloc_extent_class_record *const class_record =
      nalloc_extent_class_try_record(extent_class);
  if (record == NULL || prior == NULL || stamp == NULL ||
      class_record == NULL) {
    return NALLOC_EXTENT_HEAD_INVALID;
  }
  const uint64_t observed_word =
      atomic_load_explicit(&record->word, memory_order_acquire);
  const nalloc_extent_head_snapshot snapshot =
      nalloc_extent_head_unpack(observed_word);
  if (!nalloc_extent_head_snapshot_is_canonical(snapshot) ||
      (snapshot.state != NALLOC_EXTENT_HEAD_UNINITIALIZED &&
       snapshot.state != NALLOC_EXTENT_HEAD_AVAILABLE)) {
    return nalloc_extent_head_snapshot_is_canonical(snapshot)
               ? NALLOC_EXTENT_HEAD_STATE_MISMATCH
               : NALLOC_EXTENT_HEAD_INVALID;
  }
  if (snapshot.generation == NALLOC_EXTENT_HEAD_GENERATION_MAX) {
    const nalloc_extent_head_outcome outcome = nalloc_extent_head_cas(
        record, observed_word,
        nalloc_extent_head_pack(
            NALLOC_EXTENT_HEAD_QUARANTINED, snapshot.generation,
            nalloc_extent_head_snapshot_committed_pages(snapshot)),
        memory_order_acq_rel, memory_order_acquire);
    return outcome == NALLOC_EXTENT_HEAD_OK
               ? NALLOC_EXTENT_HEAD_GENERATION_EXHAUSTED
               : outcome;
  }
  const nalloc_extent_head_stamp next = {
      .generation = snapshot.generation + UINT32_C(1),
      .extent_class = extent_class,
      .reserved = {0U, 0U, 0U},
  };
  const uint32_t retained_pages =
      nalloc_extent_head_snapshot_committed_pages(snapshot);
  const uint64_t initializing = nalloc_extent_head_pack(
      NALLOC_EXTENT_HEAD_INITIALIZING, next.generation, retained_pages);
  const nalloc_extent_head_outcome outcome =
      nalloc_extent_head_cas(record, observed_word, initializing,
                             memory_order_acq_rel, memory_order_acquire);
  if (outcome != NALLOC_EXTENT_HEAD_OK) {
    return outcome;
  }
  nalloc_extent_head_physical retained = {0U, 0U, 0U, 0U};
  bool initial_fields_are_valid = nalloc_extent_head_record_is_zero(record);
  if (snapshot.state == NALLOC_EXTENT_HEAD_AVAILABLE) {
    retained = nalloc_extent_head_record_physical(record);
    initial_fields_are_valid =
        record->requested_size == 0U && record->alignment_shift == 0U &&
        record->extent_class.value == extent_class.value &&
        retained.committed_pages == retained_pages &&
        nalloc_extent_head_record_reserved_is_zero(record) &&
        nalloc_extent_head_physical_is_valid(extent_class, retained);
  }
  if (!initial_fields_are_valid) {
    (void)nalloc_extent_head_cas(
        record, initializing,
        nalloc_extent_head_pack(NALLOC_EXTENT_HEAD_QUARANTINED, next.generation,
                                class_record->usable_pages),
        memory_order_release, memory_order_relaxed);
    return NALLOC_EXTENT_HEAD_INVALID;
  }
  *prior = retained;
  *stamp = next;
  return NALLOC_EXTENT_HEAD_OK;
}

nalloc_extent_head_outcome
nalloc_extent_head_publish_live(nalloc_extent_head_record *record,
                                nalloc_extent_head_stamp stamp,
                                nalloc_extent_head_fields fields) {
  const bool stamp_is_valid = nalloc_extent_head_stamp_is_valid(stamp);
  const bool fields_are_valid = nalloc_extent_head_fields_are_valid(fields);
  nalloc_extent_head_snapshot initializing;
  if (record == NULL || !stamp_is_valid || !fields_are_valid ||
      fields.extent_class.value != stamp.extent_class.value ||
      !nalloc_extent_head_stamp_snapshot(
          record, stamp, NALLOC_EXTENT_HEAD_INITIALIZING, &initializing)) {
    return record == NULL || !stamp_is_valid || !fields_are_valid ||
                   fields.extent_class.value != stamp.extent_class.value
               ? NALLOC_EXTENT_HEAD_INVALID
               : NALLOC_EXTENT_HEAD_STATE_MISMATCH;
  }
  nalloc_extent_head_write_live(record, fields);
  return nalloc_extent_head_cas(record, initializing.raw,
                                nalloc_extent_head_pack(NALLOC_EXTENT_HEAD_LIVE,
                                                        stamp.generation,
                                                        fields.committed_pages),
                                memory_order_release, memory_order_relaxed);
}

static nalloc_extent_head_outcome
nalloc_extent_head_publish_available(nalloc_extent_head_record *record,
                                     nalloc_extent_head_stamp stamp,
                                     nalloc_extent_head_physical physical,
                                     nalloc_extent_head_state expected_state) {
  const bool stamp_is_valid = nalloc_extent_head_stamp_is_valid(stamp);
  const bool physical_is_valid =
      nalloc_extent_head_physical_is_valid(stamp.extent_class, physical);
  nalloc_extent_head_snapshot observed;
  if (record == NULL || !stamp_is_valid || !physical_is_valid ||
      !nalloc_extent_head_stamp_snapshot(record, stamp, expected_state,
                                         &observed)) {
    return record == NULL || !stamp_is_valid || !physical_is_valid
               ? NALLOC_EXTENT_HEAD_INVALID
               : NALLOC_EXTENT_HEAD_STATE_MISMATCH;
  }
  nalloc_extent_head_write_available(record, stamp, physical);
  return nalloc_extent_head_cas(
      record, observed.raw,
      nalloc_extent_head_pack(NALLOC_EXTENT_HEAD_AVAILABLE, stamp.generation,
                              physical.committed_pages),
      memory_order_release, memory_order_relaxed);
}

nalloc_extent_head_outcome
nalloc_extent_head_abort_claim(nalloc_extent_head_record *record,
                               nalloc_extent_head_stamp stamp,
                               nalloc_extent_head_physical physical) {
  return nalloc_extent_head_publish_available(record, stamp, physical,
                                              NALLOC_EXTENT_HEAD_INITIALIZING);
}

nalloc_extent_head_outcome
nalloc_extent_head_publish_owned(nalloc_extent_head_record *record,
                                 nalloc_extent_head_stamp stamp,
                                 nalloc_extent_head_owned_fields fields) {
  const bool stamp_is_valid = nalloc_extent_head_stamp_is_valid(stamp);
  const bool fields_are_valid =
      nalloc_extent_head_owned_fields_are_valid(fields);
  nalloc_extent_head_snapshot initializing;
  if (record == NULL || !stamp_is_valid || !fields_are_valid ||
      fields.extent_class.value != stamp.extent_class.value ||
      !nalloc_extent_head_stamp_snapshot(
          record, stamp, NALLOC_EXTENT_HEAD_INITIALIZING, &initializing)) {
    return record == NULL || !stamp_is_valid || !fields_are_valid ||
                   fields.extent_class.value != stamp.extent_class.value
               ? NALLOC_EXTENT_HEAD_INVALID
               : NALLOC_EXTENT_HEAD_STATE_MISMATCH;
  }
  nalloc_extent_head_write_owned(record, fields);
  return nalloc_extent_head_cas(
      record, initializing.raw,
      nalloc_extent_head_pack(NALLOC_EXTENT_HEAD_OWNED, stamp.generation,
                              fields.committed_pages),
      memory_order_release, memory_order_relaxed);
}

bool nalloc_extent_head_owned_fields_read(
    const nalloc_extent_head_record *record,
    nalloc_extent_head_snapshot expected_snapshot,
    nalloc_extent_head_owned_fields *fields) {
  if (record == NULL || fields == NULL ||
      expected_snapshot.state != NALLOC_EXTENT_HEAD_OWNED ||
      atomic_load_explicit(&record->word, memory_order_acquire) !=
          expected_snapshot.raw) {
    return false;
  }
  const nalloc_extent_head_owned_fields decoded =
      nalloc_extent_head_record_owned(record);
  if (record->alignment_shift != 0U ||
      !nalloc_extent_head_record_owned_tail_is_zero(record) ||
      !nalloc_extent_head_owned_fields_are_valid(decoded) ||
      decoded.committed_pages !=
          nalloc_extent_head_snapshot_committed_pages(expected_snapshot)) {
    return false;
  }
  *fields = decoded;
  return true;
}

nalloc_extent_head_outcome
nalloc_extent_head_begin_retire_owned(nalloc_extent_head_record *record,
                                      nalloc_extent_head_owned_fields *fields,
                                      nalloc_extent_head_stamp *stamp) {
  if (record == NULL || fields == NULL || stamp == NULL) {
    return NALLOC_EXTENT_HEAD_INVALID;
  }
  const uint64_t observed_word =
      atomic_load_explicit(&record->word, memory_order_acquire);
  const nalloc_extent_head_snapshot snapshot =
      nalloc_extent_head_unpack(observed_word);
  if (!nalloc_extent_head_snapshot_is_canonical(snapshot) ||
      snapshot.state != NALLOC_EXTENT_HEAD_OWNED) {
    return nalloc_extent_head_snapshot_is_canonical(snapshot)
               ? NALLOC_EXTENT_HEAD_STATE_MISMATCH
               : NALLOC_EXTENT_HEAD_INVALID;
  }
  const uint64_t retiring = nalloc_extent_head_pack(
      NALLOC_EXTENT_HEAD_RETIRING, snapshot.generation,
      nalloc_extent_head_snapshot_committed_pages(snapshot));
  const nalloc_extent_head_outcome outcome =
      nalloc_extent_head_cas(record, observed_word, retiring,
                             memory_order_acq_rel, memory_order_acquire);
  if (outcome != NALLOC_EXTENT_HEAD_OK) {
    return outcome;
  }
  const nalloc_extent_head_owned_fields owned_fields =
      nalloc_extent_head_record_owned(record);
  if (record->alignment_shift != 0U ||
      !nalloc_extent_head_record_owned_tail_is_zero(record) ||
      !nalloc_extent_head_owned_fields_are_valid(owned_fields) ||
      owned_fields.committed_pages !=
          nalloc_extent_head_snapshot_committed_pages(snapshot)) {
    (void)nalloc_extent_head_cas(
        record, retiring,
        nalloc_extent_head_pack(
            NALLOC_EXTENT_HEAD_QUARANTINED, snapshot.generation,
            nalloc_extent_head_snapshot_committed_pages(snapshot)),
        memory_order_release, memory_order_relaxed);
    return NALLOC_EXTENT_HEAD_INVALID;
  }
  *fields = owned_fields;
  *stamp = (nalloc_extent_head_stamp){
      .generation = snapshot.generation,
      .extent_class = owned_fields.extent_class,
      .reserved = {0U, 0U, 0U},
  };
  return NALLOC_EXTENT_HEAD_OK;
}

nalloc_extent_head_outcome
nalloc_extent_head_begin_retire(nalloc_extent_head_record *record,
                                nalloc_extent_head_fields *fields,
                                nalloc_extent_head_stamp *stamp) {
  if (record == NULL || fields == NULL || stamp == NULL) {
    return NALLOC_EXTENT_HEAD_INVALID;
  }
  const uint64_t observed_word =
      atomic_load_explicit(&record->word, memory_order_acquire);
  const nalloc_extent_head_snapshot snapshot =
      nalloc_extent_head_unpack(observed_word);
  if (!nalloc_extent_head_snapshot_is_canonical(snapshot) ||
      snapshot.state != NALLOC_EXTENT_HEAD_LIVE) {
    return nalloc_extent_head_snapshot_is_canonical(snapshot)
               ? NALLOC_EXTENT_HEAD_STATE_MISMATCH
               : NALLOC_EXTENT_HEAD_INVALID;
  }
  const uint64_t retiring = nalloc_extent_head_pack(
      NALLOC_EXTENT_HEAD_RETIRING, snapshot.generation,
      nalloc_extent_head_snapshot_committed_pages(snapshot));
  const nalloc_extent_head_outcome outcome =
      nalloc_extent_head_cas(record, observed_word, retiring,
                             memory_order_acq_rel, memory_order_acquire);
  if (outcome != NALLOC_EXTENT_HEAD_OK) {
    return outcome;
  }
  const nalloc_extent_head_fields live_fields =
      nalloc_extent_head_record_fields(record);
  if (!nalloc_extent_head_fields_are_valid(live_fields) ||
      !nalloc_extent_head_record_reserved_is_zero(record) ||
      live_fields.committed_pages !=
          nalloc_extent_head_snapshot_committed_pages(snapshot)) {
    (void)nalloc_extent_head_cas(
        record, retiring,
        nalloc_extent_head_pack(
            NALLOC_EXTENT_HEAD_QUARANTINED, snapshot.generation,
            nalloc_extent_head_snapshot_committed_pages(snapshot)),
        memory_order_release, memory_order_relaxed);
    return NALLOC_EXTENT_HEAD_INVALID;
  }
  *fields = live_fields;
  *stamp = (nalloc_extent_head_stamp){
      .generation = snapshot.generation,
      .extent_class = live_fields.extent_class,
      .reserved = {0U, 0U, 0U},
  };
  return NALLOC_EXTENT_HEAD_OK;
}

nalloc_extent_head_outcome
nalloc_extent_head_finish_retire(nalloc_extent_head_record *record,
                                 nalloc_extent_head_stamp stamp,
                                 nalloc_extent_head_physical physical) {
  return nalloc_extent_head_publish_available(record, stamp, physical,
                                              NALLOC_EXTENT_HEAD_RETIRING);
}

nalloc_extent_head_outcome
nalloc_extent_head_quarantine(nalloc_extent_head_record *record,
                              nalloc_extent_head_stamp stamp,
                              nalloc_extent_head_state expected_state) {
  if (record == NULL || !nalloc_extent_head_stamp_is_valid(stamp) ||
      (expected_state != NALLOC_EXTENT_HEAD_INITIALIZING &&
       expected_state != NALLOC_EXTENT_HEAD_RETIRING &&
       expected_state != NALLOC_EXTENT_HEAD_AVAILABLE)) {
    return NALLOC_EXTENT_HEAD_INVALID;
  }
  nalloc_extent_head_snapshot observed;
  if (!nalloc_extent_head_stamp_snapshot(record, stamp, expected_state,
                                         &observed)) {
    return NALLOC_EXTENT_HEAD_STATE_MISMATCH;
  }
  const nalloc_extent_class_record *const class_record =
      nalloc_extent_class_record_for(stamp.extent_class);
  const uint32_t committed_pages =
      expected_state == NALLOC_EXTENT_HEAD_AVAILABLE
          ? nalloc_extent_head_snapshot_committed_pages(observed)
          : class_record->usable_pages;
  return nalloc_extent_head_cas(
      record, observed.raw,
      nalloc_extent_head_pack(NALLOC_EXTENT_HEAD_QUARANTINED, stamp.generation,
                              committed_pages),
      memory_order_release, memory_order_relaxed);
}

bool nalloc_extent_head_snapshot_read(const nalloc_extent_head_record *record,
                                      nalloc_extent_head_snapshot *snapshot) {
  if (record == NULL || snapshot == NULL) {
    return false;
  }
  const nalloc_extent_head_snapshot decoded = nalloc_extent_head_unpack(
      atomic_load_explicit(&record->word, memory_order_acquire));
  if (!nalloc_extent_head_snapshot_is_canonical(decoded)) {
    return false;
  }
  *snapshot = decoded;
  return true;
}

bool nalloc_extent_head_fields_read(
    const nalloc_extent_head_record *record,
    nalloc_extent_head_snapshot expected_snapshot,
    nalloc_extent_head_fields *fields) {
  if (record == NULL || fields == NULL ||
      expected_snapshot.state != NALLOC_EXTENT_HEAD_LIVE ||
      atomic_load_explicit(&record->word, memory_order_acquire) !=
          expected_snapshot.raw) {
    return false;
  }
  *fields = nalloc_extent_head_record_fields(record);
  return nalloc_extent_head_fields_are_valid(*fields) &&
         fields->committed_pages ==
             nalloc_extent_head_snapshot_committed_pages(expected_snapshot) &&
         nalloc_extent_head_record_reserved_is_zero(record);
}

bool nalloc_extent_head_physical_read(
    const nalloc_extent_head_record *record,
    nalloc_extent_head_snapshot expected_snapshot,
    nalloc_extent_head_physical *physical) {
  if (record == NULL || physical == NULL ||
      expected_snapshot.state != NALLOC_EXTENT_HEAD_AVAILABLE ||
      atomic_load_explicit(&record->word, memory_order_acquire) !=
          expected_snapshot.raw) {
    return false;
  }
  const nalloc_extent_head_physical decoded =
      nalloc_extent_head_record_physical(record);
  if (record->requested_size != 0U || record->alignment_shift != 0U ||
      !nalloc_extent_head_record_reserved_is_zero(record) ||
      !nalloc_extent_head_physical_is_valid(record->extent_class, decoded) ||
      decoded.committed_pages !=
          nalloc_extent_head_snapshot_committed_pages(expected_snapshot)) {
    return false;
  }
  *physical = decoded;
  return true;
}

static bool nalloc_extent_head_available_is_canonical(
    const nalloc_extent_head_record *record) {
  return record->requested_size == 0U && record->alignment_shift == 0U &&
         nalloc_extent_head_record_reserved_is_zero(record) &&
         nalloc_extent_head_physical_is_valid(
             record->extent_class, nalloc_extent_head_record_physical(record));
}

static bool
nalloc_extent_head_owned_is_canonical(const nalloc_extent_head_record *record) {
  return record->alignment_shift == 0U &&
         nalloc_extent_head_record_owned_tail_is_zero(record) &&
         nalloc_extent_head_owned_fields_are_valid(
             nalloc_extent_head_record_owned(record));
}

bool nalloc_extent_head_is_canonical(const nalloc_extent_head_record *record) {
  nalloc_extent_head_snapshot snapshot;
  if (!nalloc_extent_head_snapshot_read(record, &snapshot)) {
    return false;
  }
  switch (snapshot.state) {
  case NALLOC_EXTENT_HEAD_UNINITIALIZED:
    return nalloc_extent_head_record_is_zero(record);
  case NALLOC_EXTENT_HEAD_AVAILABLE:
    return nalloc_extent_head_available_is_canonical(record) &&
           record->committed_pages ==
               nalloc_extent_head_snapshot_committed_pages(snapshot);
  case NALLOC_EXTENT_HEAD_INITIALIZING:
    return (nalloc_extent_head_record_is_zero(record) ||
            nalloc_extent_head_available_is_canonical(record)) &&
           record->committed_pages ==
               nalloc_extent_head_snapshot_committed_pages(snapshot);
  case NALLOC_EXTENT_HEAD_LIVE:
    return nalloc_extent_head_record_reserved_is_zero(record) &&
           record->committed_pages ==
               nalloc_extent_head_snapshot_committed_pages(snapshot) &&
           nalloc_extent_head_fields_are_valid(
               nalloc_extent_head_record_fields(record));
  case NALLOC_EXTENT_HEAD_RETIRING:
    return record->committed_pages ==
               nalloc_extent_head_snapshot_committed_pages(snapshot) &&
           ((nalloc_extent_head_record_reserved_is_zero(record) &&
             nalloc_extent_head_fields_are_valid(
                 nalloc_extent_head_record_fields(record))) ||
            nalloc_extent_head_owned_is_canonical(record));
  case NALLOC_EXTENT_HEAD_OWNED:
    return nalloc_extent_head_owned_is_canonical(record) &&
           record->committed_pages ==
               nalloc_extent_head_snapshot_committed_pages(snapshot);
  case NALLOC_EXTENT_HEAD_QUARANTINED:
    return nalloc_extent_head_record_reserved_is_zero(record) ||
           nalloc_extent_head_record_owned_tail_is_zero(record);
  default:
    return false;
  }
}
