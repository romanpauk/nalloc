#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/owner_registry.h"
#include "test-support/owner_registry_records.h"

namespace {

constexpr std::uint64_t owner_raw(nalloc_owner_registry_state state,
                                  std::uint16_t slot,
                                  std::uint32_t generation) {
  return static_cast<std::uint64_t>(state) |
         (static_cast<std::uint64_t>(generation) << 3U) |
         (static_cast<std::uint64_t>(slot) << 23U);
}

nalloc_owner_registry_record *reset_owner(std::uint16_t index) {
  EXPECT_TRUE(nalloc_test_owner_registry_record_reset(index));
  return nalloc_test_owner_registry_record(index);
}

nalloc_owner_registry_snapshot
owner_snapshot(const nalloc_owner_registry_record *record) {
  nalloc_owner_registry_snapshot snapshot{};
  EXPECT_TRUE(nalloc_owner_registry_snapshot_read(record, &snapshot));
  return snapshot;
}

TEST(OwnerRegistry, EncodesStableCompactTokensAndCacheLineRecords) {
  nalloc_owner_registry_record *const record = reset_owner(0U);
  EXPECT_EQ(nalloc_test_owner_registry_record_size(),
            NALLOC_OWNER_REGISTRY_RECORD_BYTES);
  EXPECT_EQ(nalloc_test_owner_registry_record_alignment(), 64U);
  EXPECT_TRUE(nalloc_owner_registry_atomics_are_lock_free(record));
  EXPECT_TRUE(nalloc_owner_registry_is_canonical(record));

  nalloc_owner_token token{};
  ASSERT_TRUE(nalloc_owner_registry_token_make(
      NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - 1U,
      NALLOC_OWNER_REGISTRY_GENERATION_MAX, &token));
  std::uint16_t slot = 0U;
  std::uint32_t generation = 0U;
  ASSERT_TRUE(nalloc_owner_registry_token_decode(token, &slot, &generation));
  EXPECT_EQ(slot, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX - 1U);
  EXPECT_EQ(generation, NALLOC_OWNER_REGISTRY_GENERATION_MAX);
  EXPECT_FALSE(nalloc_owner_registry_token_make(
      NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX, 1U, &token));
  EXPECT_FALSE(nalloc_owner_registry_token_make(0U, 0U, &token));
  EXPECT_FALSE(nalloc_owner_registry_token_decode(nalloc_owner_token_invalid(),
                                                  &slot, &generation));
}

TEST(OwnerRegistry, CompletesAbandonAdoptCloseAndGenerationReuse) {
  constexpr std::uint16_t slot = 7U;
  nalloc_owner_registry_record *const record = reset_owner(slot);
  nalloc_owner_token first{};
  ASSERT_EQ(nalloc_owner_registry_activate(record, slot, &first),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(owner_snapshot(record).state, NALLOC_OWNER_REGISTRY_ACTIVE);
  EXPECT_EQ(nalloc_owner_registry_record_for_token(
                nalloc_test_owner_registry_record(0U),
                NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT, first),
            record);

  ASSERT_EQ(nalloc_owner_registry_abandon(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_adoption(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_restore_abandoned(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_adoption(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_publish_adopted(record, first),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_begin_close(record, first,
                                              NALLOC_OWNER_REGISTRY_ACTIVE),
            NALLOC_OWNER_REGISTRY_OK);
  ASSERT_EQ(nalloc_owner_registry_finish_close(record, first),
            NALLOC_OWNER_REGISTRY_OK);

  nalloc_owner_token second{};
  ASSERT_EQ(nalloc_owner_registry_activate(record, slot, &second),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_NE(second.value, first.value);
  EXPECT_EQ(nalloc_owner_registry_abandon(record, first),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
  EXPECT_EQ(owner_snapshot(record).token.value, second.value);
}

TEST(OwnerRegistry, GenerationExhaustionQuarantinesRatherThanWrapping) {
  constexpr std::uint16_t index = 5U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  ASSERT_TRUE(nalloc_test_owner_registry_force_control(
      index, owner_raw(NALLOC_OWNER_REGISTRY_AVAILABLE, index,
                       NALLOC_OWNER_REGISTRY_GENERATION_MAX)));
  nalloc_owner_token output = nalloc_owner_token_make(123U);
  EXPECT_EQ(nalloc_owner_registry_activate(owner, index, &output),
            NALLOC_OWNER_REGISTRY_GENERATION_EXHAUSTED);
  EXPECT_EQ(output.value, 123U);
  EXPECT_EQ(owner_snapshot(owner).state, NALLOC_OWNER_REGISTRY_QUARANTINED);
}

TEST(OwnerRegistry, ActiveOwnerCanQuarantineDetachedCleanupFailure) {
  constexpr std::uint16_t index = 11U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  nalloc_owner_token token{};
  ASSERT_EQ(nalloc_owner_registry_activate(owner, index, &token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_owner_registry_quarantine_active(owner, token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(owner_snapshot(owner).state, NALLOC_OWNER_REGISTRY_QUARANTINED);
  EXPECT_EQ(nalloc_owner_registry_quarantine_active(owner, token),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
}

TEST(OwnerRegistry, RejectsInvalidStateAndCorruptionWithoutOutputs) {
  constexpr std::uint16_t index = 8U;
  nalloc_owner_registry_record *const owner = reset_owner(index);
  nalloc_owner_token token = nalloc_owner_token_make(55U);
  EXPECT_EQ(nalloc_owner_registry_activate(nullptr, index, &token),
            NALLOC_OWNER_REGISTRY_INVALID);
  EXPECT_EQ(nalloc_owner_registry_activate(owner, index, nullptr),
            NALLOC_OWNER_REGISTRY_INVALID);
  EXPECT_EQ(token.value, 55U);
  EXPECT_FALSE(nalloc_owner_registry_initialize(nullptr));
  EXPECT_FALSE(nalloc_owner_registry_atomics_are_lock_free(nullptr));
  EXPECT_EQ(nalloc_owner_registry_record_for_token(nullptr, 1U, token),
            nullptr);

  ASSERT_TRUE(nalloc_test_owner_registry_force_control(
      index, owner_raw(NALLOC_OWNER_REGISTRY_UNINITIALIZED, 1U, 0U)));
  EXPECT_FALSE(nalloc_owner_registry_is_canonical(owner));
  EXPECT_FALSE(nalloc_owner_registry_snapshot_read(owner, nullptr));
  EXPECT_EQ(nalloc_owner_registry_activate(owner, index, &token),
            NALLOC_OWNER_REGISTRY_INVALID);
  EXPECT_EQ(token.value, 55U);
}

} // namespace
