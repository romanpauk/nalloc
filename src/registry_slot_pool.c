#include "nalloc/internal/registry_slot_pool.h"

#include <string.h>

#include "nalloc/internal/bits.h"

static bool nalloc_registry_slot_pool_dimensions_are_valid(
    const nalloc_registry_slot_pool *pool) {
  return pool != NULL && pool->slot_count != 0U &&
         pool->first_slot < NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX &&
         pool->slot_count <=
             NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - pool->first_slot;
}

// Compact dimensions deliberately retain their domain storage types.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
static uint64_t nalloc_registry_slot_pool_word_valid(uint16_t slot_count,
                                                     uint8_t word) {
  const uint16_t first = (uint16_t)((uint16_t)word * UINT16_C(64));
  return first < slot_count
             ? nalloc_u64_low_bits((unsigned int)(slot_count - first))
             : UINT64_C(0);
}

bool nalloc_registry_slot_pool_atomics_are_lock_free(
    const nalloc_registry_slot_pool *pool) {
  if (pool == NULL) {
    return false;
  }
  for (uint8_t word = 0U; word < NALLOC_REGISTRY_SLOT_POOL_WORDS; ++word) {
    if (!atomic_is_lock_free(&pool->available_words[word])) {
      return false;
    }
  }
  return true;
}

bool nalloc_registry_slot_pool_initialize(nalloc_registry_slot_pool *pool,
                                          uint16_t first_slot,
                                          uint16_t slot_count) {
  if (pool == NULL || slot_count == 0U ||
      first_slot >= NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX ||
      slot_count > NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - first_slot) {
    return false;
  }
  for (uint8_t word = 0U; word < NALLOC_REGISTRY_SLOT_POOL_WORDS; ++word) {
    atomic_init(&pool->available_words[word],
                nalloc_registry_slot_pool_word_valid(slot_count, word));
  }
  pool->first_slot = first_slot;
  pool->slot_count = slot_count;
  (void)memset(pool->padding, 0, sizeof(pool->padding));
  return nalloc_registry_slot_pool_atomics_are_lock_free(pool);
}

static bool nalloc_registry_slot_pool_try_range(nalloc_registry_slot_pool *pool,
                                                uint16_t first_local,
                                                uint16_t end_local,
                                                nalloc_slot_id *slot) {
  if (first_local >= end_local) {
    return false;
  }
  const uint8_t first_word = (uint8_t)(first_local / UINT16_C(64));
  const uint8_t last_word = (uint8_t)((end_local - UINT16_C(1)) / UINT16_C(64));
  for (uint8_t word = first_word; word <= last_word; ++word) {
    const uint64_t actual = atomic_load_explicit(&pool->available_words[word],
                                                 memory_order_relaxed);
    uint64_t candidates = actual;
    if (word == first_word) {
      candidates &= ~nalloc_u64_low_bits(first_local % UINT16_C(64));
    }
    if (word == last_word && end_local % UINT16_C(64) != 0U) {
      candidates &= nalloc_u64_low_bits(end_local % UINT16_C(64));
    }
    if (candidates == 0U) {
      continue;
    }
    const unsigned int bit = nalloc_u64_trailing_zeroes(candidates);
    const uint64_t desired = actual & ~(UINT64_C(1) << bit);
    uint64_t expected = actual;
    if (atomic_compare_exchange_strong_explicit(
            &pool->available_words[word], &expected, desired,
            memory_order_acquire, memory_order_relaxed)) {
      const uint16_t local =
          (uint16_t)((uint16_t)word * UINT16_C(64) + (uint16_t)bit);
      *slot = nalloc_slot_id_make((uint16_t)(pool->first_slot + local));
      return true;
    }
  }
  return false;
}

nalloc_registry_slot_pool_result
nalloc_registry_slot_pool_try_acquire(nalloc_registry_slot_pool *pool,
                                      uint16_t start_local,
                                      nalloc_slot_id *slot) {
  if (!nalloc_registry_slot_pool_dimensions_are_valid(pool) || slot == NULL ||
      start_local >= pool->slot_count) {
    return NALLOC_REGISTRY_SLOT_POOL_INVALID;
  }
  nalloc_slot_id acquired = nalloc_slot_id_invalid();
  if (nalloc_registry_slot_pool_try_range(pool, start_local, pool->slot_count,
                                          &acquired) ||
      nalloc_registry_slot_pool_try_range(pool, 0U, start_local, &acquired)) {
    *slot = acquired;
    return NALLOC_REGISTRY_SLOT_POOL_ACQUIRED;
  }
  return NALLOC_REGISTRY_SLOT_POOL_UNAVAILABLE;
}

bool nalloc_registry_slot_pool_release_checked(nalloc_registry_slot_pool *pool,
                                               nalloc_slot_id slot) {
  if (!nalloc_registry_slot_pool_dimensions_are_valid(pool) ||
      !nalloc_slot_id_is_valid(slot) || slot.value < pool->first_slot) {
    return false;
  }
  const uint16_t local = (uint16_t)(slot.value - pool->first_slot);
  if (local >= pool->slot_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(local / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (local % UINT16_C(64));
  const uint64_t previous = atomic_fetch_or_explicit(
      &pool->available_words[word], bit, memory_order_release);
  return (previous & bit) == 0U;
}

bool nalloc_registry_slot_pool_is_canonical(
    const nalloc_registry_slot_pool *pool) {
  if (!nalloc_registry_slot_pool_dimensions_are_valid(pool)) {
    return false;
  }
  for (uint8_t word = 0U; word < NALLOC_REGISTRY_SLOT_POOL_WORDS; ++word) {
    const uint64_t actual = atomic_load_explicit(&pool->available_words[word],
                                                 memory_order_relaxed);
    if ((actual &
         ~nalloc_registry_slot_pool_word_valid(pool->slot_count, word)) != 0U) {
      return false;
    }
  }
  for (size_t index = 0U; index < sizeof(pool->padding); ++index) {
    if (pool->padding[index] != 0U) {
      return false;
    }
  }
  return true;
}
