#include "test-support/registry_slot_pools.h"

#include <stdatomic.h>

static NALLOC_ALIGNAS(64)
    nalloc_registry_slot_pool pools[NALLOC_TEST_REGISTRY_SLOT_POOL_COUNT];

bool nalloc_test_registry_slot_pool_reset(uint8_t pool_index,
                                          uint16_t first_slot,
                                          uint16_t slot_count) {
  return pool_index < NALLOC_TEST_REGISTRY_SLOT_POOL_COUNT &&
         nalloc_registry_slot_pool_initialize(&pools[pool_index], first_slot,
                                              slot_count);
}

nalloc_registry_slot_pool *nalloc_test_registry_slot_pool(uint8_t pool_index) {
  return pool_index < NALLOC_TEST_REGISTRY_SLOT_POOL_COUNT ? &pools[pool_index]
                                                           : NULL;
}

size_t nalloc_test_registry_slot_pool_size(void) {
  return sizeof(nalloc_registry_slot_pool);
}

size_t nalloc_test_registry_slot_pool_alignment(void) {
  return _Alignof(nalloc_registry_slot_pool);
}

// Fixture indices deliberately retain their compact domain types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool nalloc_test_registry_slot_pool_force_word(uint8_t pool_index,
                                               uint8_t word_index,
                                               uint64_t value) {
  nalloc_registry_slot_pool *const pool =
      nalloc_test_registry_slot_pool(pool_index);
  if (pool == NULL || word_index >= NALLOC_REGISTRY_SLOT_POOL_WORDS) {
    return false;
  }
  atomic_store_explicit(&pool->available_words[word_index], value,
                        memory_order_relaxed);
  return true;
}
