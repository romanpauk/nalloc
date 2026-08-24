#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/registry_slot_pool.h"
#include "test-support/registry_slot_pools.h"

namespace {

nalloc_registry_slot_pool *reset_pool(std::uint8_t index,
                                      std::uint16_t first_slot,
                                      std::uint16_t slot_count) {
  EXPECT_TRUE(
      nalloc_test_registry_slot_pool_reset(index, first_slot, slot_count));
  return nalloc_test_registry_slot_pool(index);
}

TEST(RegistrySlotPool, UsesCompactPointerFreeLockFreeMaximumPlane) {
  nalloc_registry_slot_pool *const pool =
      reset_pool(0U, 0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX);
  ASSERT_NE(pool, nullptr);
  EXPECT_EQ(nalloc_test_registry_slot_pool_size(),
            NALLOC_REGISTRY_SLOT_POOL_BYTES);
  EXPECT_EQ(nalloc_test_registry_slot_pool_alignment(), 64U);
  EXPECT_TRUE(nalloc_registry_slot_pool_atomics_are_lock_free(pool));
  EXPECT_TRUE(nalloc_registry_slot_pool_is_canonical(pool));
}

TEST(RegistrySlotPool, StartsAtHintWrapsAndMapsOneGlobalRange) {
  constexpr std::uint16_t first_slot = 100U;
  constexpr std::uint16_t slot_count = 130U;
  nalloc_registry_slot_pool *const pool =
      reset_pool(0U, first_slot, slot_count);
  ASSERT_NE(pool, nullptr);

  nalloc_slot_id first = nalloc_slot_id_invalid();
  ASSERT_EQ(nalloc_registry_slot_pool_try_acquire(pool, 65U, &first),
            NALLOC_REGISTRY_SLOT_POOL_ACQUIRED);
  EXPECT_EQ(first.value, first_slot + 65U);

  for (std::uint16_t local = 66U; local < slot_count; ++local) {
    nalloc_slot_id slot = nalloc_slot_id_invalid();
    ASSERT_EQ(nalloc_registry_slot_pool_try_acquire(pool, 65U, &slot),
              NALLOC_REGISTRY_SLOT_POOL_ACQUIRED);
    EXPECT_EQ(slot.value, first_slot + local);
  }
  nalloc_slot_id wrapped = nalloc_slot_id_invalid();
  ASSERT_EQ(nalloc_registry_slot_pool_try_acquire(pool, 65U, &wrapped),
            NALLOC_REGISTRY_SLOT_POOL_ACQUIRED);
  EXPECT_EQ(wrapped.value, first_slot);

  EXPECT_TRUE(nalloc_registry_slot_pool_release_checked(pool, first));
  EXPECT_FALSE(nalloc_registry_slot_pool_release_checked(pool, first));
  nalloc_slot_id reacquired = nalloc_slot_id_invalid();
  EXPECT_EQ(nalloc_registry_slot_pool_try_acquire(pool, 65U, &reacquired),
            NALLOC_REGISTRY_SLOT_POOL_ACQUIRED);
  EXPECT_EQ(reacquired.value, first.value);
}

TEST(RegistrySlotPool, AcquiresEveryProductionSlotExactlyOnce) {
  constexpr std::uint16_t count = NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX;
  nalloc_registry_slot_pool *const pool = reset_pool(0U, 0U, count);
  ASSERT_NE(pool, nullptr);
  std::array<bool, count> seen{};
  for (std::uint16_t index = 0U; index < count; ++index) {
    nalloc_slot_id slot = nalloc_slot_id_invalid();
    ASSERT_EQ(nalloc_registry_slot_pool_try_acquire(pool, count - 1U, &slot),
              NALLOC_REGISTRY_SLOT_POOL_ACQUIRED);
    ASSERT_LT(slot.value, count);
    EXPECT_FALSE(seen[slot.value]);
    seen[slot.value] = true;
  }
  nalloc_slot_id unchanged = nalloc_slot_id_make(17U);
  EXPECT_EQ(nalloc_registry_slot_pool_try_acquire(pool, 0U, &unchanged),
            NALLOC_REGISTRY_SLOT_POOL_UNAVAILABLE);
  EXPECT_EQ(unchanged.value, 17U);
  for (const bool present : seen) {
    EXPECT_TRUE(present);
  }
}

TEST(RegistrySlotPool, ConcurrentChurnNeverDuplicatesALiveClaim) {
  constexpr std::size_t thread_count = 8U;
  constexpr std::size_t iterations = 2000U;
  constexpr std::uint16_t count = 257U;
  nalloc_registry_slot_pool *const pool = reset_pool(0U, 300U, count);
  ASSERT_NE(pool, nullptr);
  std::array<std::atomic_bool, count> live{};
  std::atomic_bool failed{false};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread_index = 0U; thread_index < thread_count;
       ++thread_index) {
    threads[thread_index] = std::thread([&, thread_index] {
      for (std::size_t iteration = 0U; iteration < iterations; ++iteration) {
        nalloc_slot_id slot = nalloc_slot_id_invalid();
        while (nalloc_registry_slot_pool_try_acquire(
                   pool,
                   static_cast<std::uint16_t>((thread_index * 31U + iteration) %
                                              count),
                   &slot) == NALLOC_REGISTRY_SLOT_POOL_UNAVAILABLE) {
          std::this_thread::yield();
        }
        const std::size_t local = slot.value - 300U;
        if (local >= count || live[local].exchange(true)) {
          failed.store(true, std::memory_order_relaxed);
          return;
        }
        if (!live[local].exchange(false) ||
            !nalloc_registry_slot_pool_release_checked(pool, slot)) {
          failed.store(true, std::memory_order_relaxed);
          return;
        }
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  EXPECT_TRUE(nalloc_registry_slot_pool_is_canonical(pool));
}

TEST(RegistrySlotPool, RejectsInvalidDimensionsCorruptionAndOutputs) {
  EXPECT_FALSE(nalloc_test_registry_slot_pool_reset(
      0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX, 1U));
  EXPECT_FALSE(nalloc_test_registry_slot_pool_reset(0U, 0U, 0U));
  nalloc_registry_slot_pool *const pool = reset_pool(0U, 4090U, 5U);
  ASSERT_NE(pool, nullptr);
  nalloc_slot_id unchanged = nalloc_slot_id_make(77U);
  EXPECT_EQ(nalloc_registry_slot_pool_try_acquire(pool, 5U, &unchanged),
            NALLOC_REGISTRY_SLOT_POOL_INVALID);
  EXPECT_EQ(unchanged.value, 77U);
  EXPECT_EQ(nalloc_registry_slot_pool_try_acquire(nullptr, 0U, &unchanged),
            NALLOC_REGISTRY_SLOT_POOL_INVALID);
  EXPECT_FALSE(nalloc_registry_slot_pool_release_checked(
      pool, nalloc_slot_id_make(4089U)));
  EXPECT_FALSE(nalloc_registry_slot_pool_release_checked(
      pool, nalloc_slot_id_make(4095U)));
  ASSERT_TRUE(nalloc_test_registry_slot_pool_force_word(0U, 63U, 1U));
  EXPECT_FALSE(nalloc_registry_slot_pool_is_canonical(pool));
}

} // namespace
