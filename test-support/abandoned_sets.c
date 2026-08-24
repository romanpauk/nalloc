#include "test-support/abandoned_sets.h"

#include <stdatomic.h>

static NALLOC_ALIGNAS(64)
    nalloc_abandoned_set sets[NALLOC_TEST_ABANDONED_SET_COUNT];

bool nalloc_test_abandoned_set_reset(uint8_t set_index) {
  return set_index < NALLOC_TEST_ABANDONED_SET_COUNT &&
         nalloc_abandoned_set_initialize(&sets[set_index]);
}

nalloc_abandoned_set *nalloc_test_abandoned_set(uint8_t set_index) {
  return set_index < NALLOC_TEST_ABANDONED_SET_COUNT ? &sets[set_index] : NULL;
}

size_t nalloc_test_abandoned_set_size(void) {
  return sizeof(nalloc_abandoned_set);
}

size_t nalloc_test_abandoned_set_alignment(void) {
  return _Alignof(nalloc_abandoned_set);
}

// Fixture coordinates deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_abandoned_set_force_group(uint8_t set_index, uint8_t group,
                                           uint64_t raw) {
  nalloc_abandoned_set *const set = nalloc_test_abandoned_set(set_index);
  if (set == NULL || group >= NALLOC_ABANDONED_SET_GROUP_COUNT) {
    return false;
  }
  atomic_store_explicit(&set->groups[group], raw, memory_order_relaxed);
  return true;
}

// Fixture coordinates deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_abandoned_set_load_group(uint8_t set_index, uint8_t group,
                                          uint64_t *raw) {
  nalloc_abandoned_set *const set = nalloc_test_abandoned_set(set_index);
  if (set == NULL || raw == NULL || group >= NALLOC_ABANDONED_SET_GROUP_COUNT) {
    return false;
  }
  *raw = atomic_load_explicit(&set->groups[group], memory_order_relaxed);
  return true;
}
