#include "nalloc/internal/abandoned_set.h"

#include "nalloc/internal/bits.h"

static uint8_t nalloc_abandoned_set_group_count(uint16_t record_count) {
  return (
      uint8_t)((record_count + NALLOC_ABANDONED_SET_GROUP_BITS - UINT16_C(1)) /
               NALLOC_ABANDONED_SET_GROUP_BITS);
}

// Geometry dimensions deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
static uint64_t nalloc_abandoned_set_group_valid(uint16_t record_count,
                                                 uint8_t group) {
  const uint16_t first =
      (uint16_t)((uint16_t)group * NALLOC_ABANDONED_SET_GROUP_BITS);
  if (first >= record_count) {
    return UINT64_C(0);
  }
  return nalloc_u64_low_bits((unsigned int)(record_count - first));
}

static bool nalloc_abandoned_set_dimensions_are_valid(
    const nalloc_abandoned_set *set,
    const nalloc_owner_registry_record *records, uint16_t first_slot,
    uint16_t record_count) {
  return set != NULL && records != NULL && record_count != 0U &&
         first_slot < NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX &&
         record_count <= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - first_slot;
}

static void nalloc_abandoned_set_signal_slot(nalloc_abandoned_set *set,
                                             uint16_t slot) {
  const uint8_t group = (uint8_t)(slot / NALLOC_ABANDONED_SET_GROUP_BITS);
  const uint64_t bit = UINT64_C(1) << (slot % NALLOC_ABANDONED_SET_GROUP_BITS);
  (void)atomic_fetch_or_explicit(&set->groups[group], bit,
                                 memory_order_release);
}

static bool
nalloc_abandoned_set_try_record(nalloc_owner_registry_record *record,
                                nalloc_owner_token *token) {
  nalloc_owner_registry_snapshot snapshot;
  if (!nalloc_owner_registry_snapshot_read(record, &snapshot) ||
      snapshot.state != NALLOC_OWNER_REGISTRY_ABANDONED) {
    return false;
  }
  if (nalloc_owner_registry_begin_adoption(record, snapshot.token) !=
      NALLOC_OWNER_REGISTRY_OK) {
    return false;
  }
  *token = snapshot.token;
  return true;
}

bool nalloc_abandoned_set_initialize(nalloc_abandoned_set *set) {
  if (set == NULL) {
    return false;
  }
  for (uint8_t group = 0U; group < NALLOC_ABANDONED_SET_GROUP_COUNT; ++group) {
    atomic_init(&set->groups[group], UINT64_C(0));
  }
  return true;
}

bool nalloc_abandoned_set_atomics_are_lock_free(
    const nalloc_abandoned_set *set) {
  return set != NULL && atomic_is_lock_free(&set->groups[0]);
}

nalloc_abandoned_set_result
nalloc_abandoned_set_publish(nalloc_abandoned_set *set,
                             nalloc_owner_registry_record *records,
                             uint16_t record_count, nalloc_owner_token token) {
  return nalloc_abandoned_set_publish_range(set, records, 0U, record_count,
                                            token);
}

nalloc_abandoned_set_result nalloc_abandoned_set_publish_range(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t first_slot, uint16_t record_count, nalloc_owner_token token) {
  if (!nalloc_abandoned_set_dimensions_are_valid(set, records, first_slot,
                                                 record_count)) {
    return NALLOC_ABANDONED_SET_INVALID;
  }
  uint16_t slot = 0U;
  uint32_t generation = 0U;
  if (!nalloc_owner_registry_token_decode(token, &slot, &generation) ||
      slot < first_slot || slot - first_slot >= record_count) {
    return NALLOC_ABANDONED_SET_INVALID;
  }
  (void)generation;
  const uint16_t local_slot = (uint16_t)(slot - first_slot);
  nalloc_owner_registry_snapshot snapshot;
  if (!nalloc_owner_registry_snapshot_read(&records[local_slot], &snapshot)) {
    return NALLOC_ABANDONED_SET_INVALID;
  }
  if (snapshot.state != NALLOC_OWNER_REGISTRY_ABANDONED ||
      !nalloc_owner_token_equal(snapshot.token, token)) {
    return NALLOC_ABANDONED_SET_STATE_MISMATCH;
  }
  nalloc_abandoned_set_signal_slot(set, local_slot);
  return NALLOC_ABANDONED_SET_OK;
}

static bool nalloc_abandoned_set_try_signaled_group(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t record_count, uint8_t group, nalloc_owner_token *token) {
  uint64_t candidates =
      atomic_load_explicit(&set->groups[group], memory_order_acquire) &
      nalloc_abandoned_set_group_valid(record_count, group);
  while (candidates != 0U) {
    const unsigned int bit_index = nalloc_u64_trailing_zeroes(candidates);
    const uint64_t bit = UINT64_C(1) << bit_index;
    candidates &= candidates - UINT64_C(1);
    const uint64_t previous = atomic_fetch_and_explicit(
        &set->groups[group], ~bit, memory_order_acquire);
    if ((previous & bit) == 0U) {
      continue;
    }
    const uint16_t slot =
        (uint16_t)((uint16_t)group * NALLOC_ABANDONED_SET_GROUP_BITS +
                   bit_index);
    if (nalloc_abandoned_set_try_record(&records[slot], token)) {
      return true;
    }
    nalloc_owner_registry_snapshot snapshot;
    if (nalloc_owner_registry_snapshot_read(&records[slot], &snapshot) &&
        snapshot.state == NALLOC_OWNER_REGISTRY_ABANDONED) {
      nalloc_abandoned_set_signal_slot(set, slot);
    }
  }
  return false;
}

// Geometry dimensions deliberately retain their compact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static bool nalloc_abandoned_set_scan_group(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t record_count, uint8_t group, nalloc_owner_token *token) {
  const uint16_t first =
      (uint16_t)((uint16_t)group * NALLOC_ABANDONED_SET_GROUP_BITS);
  const uint16_t remaining = (uint16_t)(record_count - first);
  const uint16_t count = remaining < NALLOC_ABANDONED_SET_GROUP_BITS
                             ? remaining
                             : NALLOC_ABANDONED_SET_GROUP_BITS;
  for (uint16_t offset = 0U; offset < count; ++offset) {
    const uint16_t slot = (uint16_t)(first + offset);
    if (nalloc_abandoned_set_try_record(&records[slot], token)) {
      const uint64_t bit = UINT64_C(1)
                           << (slot % NALLOC_ABANDONED_SET_GROUP_BITS);
      (void)atomic_fetch_and_explicit(&set->groups[group], ~bit,
                                      memory_order_relaxed);
      return true;
    }
  }
  return false;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

// Search dimensions deliberately retain their compact domain types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_abandoned_set_result nalloc_abandoned_set_try_adopt(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t record_count, uint8_t start_group, uint8_t group_budget,
    nalloc_owner_token *adopting_token) {
  return nalloc_abandoned_set_try_adopt_range(set, records, 0U, record_count,
                                              start_group, group_budget,
                                              adopting_token);
}

nalloc_abandoned_set_result nalloc_abandoned_set_try_adopt_range(
    nalloc_abandoned_set *set, nalloc_owner_registry_record *records,
    uint16_t first_slot, uint16_t record_count, uint8_t start_group,
    uint8_t group_budget, nalloc_owner_token *adopting_token) {
  if (!nalloc_abandoned_set_dimensions_are_valid(set, records, first_slot,
                                                 record_count) ||
      adopting_token == NULL) {
    return NALLOC_ABANDONED_SET_INVALID;
  }
  const uint8_t group_count = nalloc_abandoned_set_group_count(record_count);
  if (start_group >= group_count || group_budget == 0U ||
      group_budget > group_count) {
    return NALLOC_ABANDONED_SET_INVALID;
  }

  nalloc_owner_token token = nalloc_owner_token_invalid();
  for (uint8_t offset = 0U; offset < group_budget; ++offset) {
    const uint8_t group = (uint8_t)((start_group + offset) % group_count);
    if (nalloc_abandoned_set_try_signaled_group(set, records, record_count,
                                                group, &token)) {
      *adopting_token = token;
      return NALLOC_ABANDONED_SET_OK;
    }
  }
  for (uint8_t offset = 0U; offset < group_budget; ++offset) {
    const uint8_t group = (uint8_t)((start_group + offset) % group_count);
    if (nalloc_abandoned_set_scan_group(set, records, record_count, group,
                                        &token)) {
      *adopting_token = token;
      return NALLOC_ABANDONED_SET_OK;
    }
  }
  return NALLOC_ABANDONED_SET_NONE;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

bool nalloc_abandoned_set_pending_count(const nalloc_abandoned_set *set,
                                        uint16_t record_count,
                                        uint16_t *pending_count) {
  if (set == NULL || pending_count == NULL || record_count == 0U ||
      record_count > NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX) {
    return false;
  }
  const uint8_t group_count = nalloc_abandoned_set_group_count(record_count);
  uint16_t count = 0U;
  for (uint8_t group = 0U; group < group_count; ++group) {
    const uint64_t pending =
        atomic_load_explicit(&set->groups[group], memory_order_relaxed) &
        nalloc_abandoned_set_group_valid(record_count, group);
    count = (uint16_t)(count + nalloc_u64_population_count(pending));
  }
  *pending_count = count;
  return true;
}

bool nalloc_abandoned_set_is_canonical(const nalloc_abandoned_set *set,
                                       uint16_t record_count) {
  if (set == NULL || record_count == 0U ||
      record_count > NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX) {
    return false;
  }
  for (uint8_t group = 0U; group < NALLOC_ABANDONED_SET_GROUP_COUNT; ++group) {
    const uint64_t actual =
        atomic_load_explicit(&set->groups[group], memory_order_relaxed);
    if ((actual & ~nalloc_abandoned_set_group_valid(record_count, group)) !=
        0U) {
      return false;
    }
  }
  return true;
}
