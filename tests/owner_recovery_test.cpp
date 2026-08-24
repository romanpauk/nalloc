#include <cstddef>
#include <cstdint>
#include <cstring>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/manifest_plane.h"
#include "nalloc/internal/owner_recovery.h"
#include "nalloc/internal/run_plane.h"
#include "test-support/abandoned_sets.h"
#include "test-support/chunk_claim_groups.h"
#include "test-support/owner_registry_records.h"

namespace {

constexpr std::uint32_t group_count = 4U;
constexpr std::uint16_t record_count = 4U;

bool reset_claim_plane() {
  for (std::uint32_t group = 0U; group < group_count; ++group) {
    if (!nalloc_test_chunk_claim_group_reset(
            group, nalloc_chunk_id_make(group * NALLOC_CHUNK_CLAIM_CAPACITY),
            NALLOC_CHUNK_CLAIM_CAPACITY)) {
      return false;
    }
  }
  return nalloc_test_chunk_claim_directory_reset(0U, group_count);
}

nalloc_owner_registry_state registry_state(std::uint16_t slot) {
  nalloc_owner_registry_snapshot snapshot{};
  EXPECT_TRUE(nalloc_owner_registry_snapshot_read(
      nalloc_test_owner_registry_record(slot), &snapshot));
  return snapshot.state;
}

class OwnerRecoveryPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_test_owner_registry_record_range_reset(0U, record_count) ||
        !nalloc_test_abandoned_set_reset(0U)) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
  }

  void TearDown() override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_layout() {
    if (status_ != NALLOC_VM_OK) {
      GTEST_SKIP() << "platform could not reserve guarded G1 geometry";
    }
  }

  nalloc_owner_token activate(std::uint16_t slot, nalloc_page_arena *arena) {
    nalloc_owner_token token{};
    EXPECT_EQ(nalloc_owner_registry_activate(
                  nalloc_test_owner_registry_record(slot), slot, &token),
              NALLOC_OWNER_REGISTRY_OK);
    EXPECT_TRUE(nalloc_page_arena_initialize(arena, token));
    return token;
  }

  nalloc_chunk_id acquire(nalloc_page_arena *arena, std::uint16_t start_local) {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    const nalloc_page_arena_result result = nalloc_page_arena_acquire_chunk(
        arena, nalloc_test_chunk_claim_directory(),
        nalloc_test_chunk_claim_groups(), group_count, &layout_, backend_, 0U,
        start_local, group_count, &chunk);
    EXPECT_EQ(result.outcome, NALLOC_PAGE_ARENA_OK);
    return chunk;
  }

  nalloc_owner_recovery_result abandon(const nalloc_page_arena *arena,
                                       nalloc_owner_token token) {
    return nalloc_owner_recovery_abandon(
        nalloc_test_abandoned_set(0U), nalloc_test_owner_registry_record(0U),
        record_count, arena, &layout_, backend_, token);
  }

  nalloc_owner_recovery_result adopt(nalloc_page_arena *arena,
                                     nalloc_owner_token *token) {
    return nalloc_owner_recovery_try_adopt(
        nalloc_test_abandoned_set(0U), nalloc_test_owner_registry_record(0U),
        record_count, &layout_, 0U, 1U, arena, token);
  }

  nalloc_owned_chunk_manifest *resolve_manifest() {
    nalloc_owned_chunk_manifest *manifest = nullptr;
    EXPECT_TRUE(nalloc_manifest_plane_resolve(&layout_, 0U, &manifest));
    return manifest;
  }

  std::uint64_t first_manifest_entry() {
    std::uint64_t raw = 0U;
    nalloc_owned_chunk_manifest *const manifest = resolve_manifest();
    if (manifest != nullptr) {
      std::memcpy(&raw, reinterpret_cast<const std::byte *>(manifest),
                  sizeof(raw));
    }
    return raw;
  }

  void force_first_manifest_entry(std::uint64_t raw) {
    nalloc_owned_chunk_manifest *const manifest = resolve_manifest();
    ASSERT_NE(manifest, nullptr);
    std::memcpy(reinterpret_cast<std::byte *>(manifest), &raw, sizeof(raw));
  }

  nalloc_page_id publish_medium_return(nalloc_page_arena *arena,
                                       nalloc_owner_token owner) {
    nalloc_page_id page = nalloc_page_id_invalid();
    EXPECT_TRUE(nalloc_page_arena_allocate_run(
        arena, &layout_, 0U, NALLOC_RUN_HEAD_MIN_PAGES, &page));
    nalloc_page_descriptor descriptor{};
    EXPECT_TRUE(nalloc_page_descriptor_make_page_run(
        {page, NALLOC_RUN_HEAD_MIN_PAGES, 0U}, &descriptor));
    EXPECT_EQ(nalloc_page_arena_publish_reserved_run(
                  arena, &layout_, backend_, page, NALLOC_RUN_HEAD_MIN_PAGES,
                  descriptor)
                  .outcome,
              NALLOC_PAGE_ARENA_OK);
    nalloc_run_head_record *record = nullptr;
    const nalloc_metadata_transaction_result prepared =
        nalloc_run_plane_prepare(&layout_, page, owner, backend_, &record);
    EXPECT_EQ(prepared.outcome, NALLOC_METADATA_TRANSACTION_READY);
    EXPECT_NE(record, nullptr);
    if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY ||
        record == nullptr) {
      return nalloc_page_id_invalid();
    }
    nalloc_run_head_stamp stamp{};
    const std::size_t span = layout_.page_size * NALLOC_RUN_HEAD_MIN_PAGES;
    EXPECT_LE(span, UINT32_MAX);
    EXPECT_EQ(
        nalloc_run_head_activate(
            record, owner,
            {static_cast<std::uint32_t>(span), NALLOC_RUN_HEAD_MIN_PAGES, 0U,
             0U, static_cast<std::uint8_t>(layout_.geometry.page_shift),
             NALLOC_RUN_HEAD_FLAG_COMMITTED},
            &stamp),
        NALLOC_RUN_HEAD_OK);
    EXPECT_EQ(
        nalloc_owner_registry_return_run(nalloc_test_owner_registry_record(0U),
                                         owner, page, record, stamp),
        NALLOC_OWNER_REGISTRY_OK);
    return page;
  }

  nalloc_run_head_record *resolve_medium_run(nalloc_page_id page) {
    nalloc_run_head_record *record = nullptr;
    EXPECT_TRUE(nalloc_run_plane_resolve(&layout_, page, &record));
    return record;
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_SYSTEM_ERROR};
  nalloc_geometry_layout layout_{};
};

TEST_F(OwnerRecoveryPlatform,
       PublishesAndRestoresExactStableDomainWithoutChunkTransition) {
  require_layout();
  nalloc_page_arena original{};
  const nalloc_owner_token owner = activate(0U, &original);
  const nalloc_chunk_id first = acquire(&original, 7U);
  const nalloc_chunk_id second = acquire(&original, 19U);

  nalloc_page_id run = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_run(&original, &layout_, 0U, 4U, &run));
  nalloc_page_descriptor descriptor{};
  ASSERT_TRUE(nalloc_page_descriptor_make_page_run({run, 4U, 0U}, &descriptor));
  ASSERT_EQ(nalloc_page_arena_publish_reserved_run(
                &original, &layout_, backend_, run, 4U, descriptor)
                .outcome,
            NALLOC_PAGE_ARENA_OK);

  std::uint64_t lifecycle_before[2]{};
  const nalloc_chunk_id chunks[2]{first, second};
  for (std::size_t index = 0U; index < 2U; ++index) {
    std::uintptr_t address = 0U;
    ASSERT_TRUE(nalloc_geometry_layout_lifecycle_record_checked(
        &layout_, chunks[index], &address));
    // NOLINTBEGIN(performance-no-int-to-ptr)
    auto *const record =
        reinterpret_cast<nalloc_chunk_lifecycle_record *>(address);
    // NOLINTEND(performance-no-int-to-ptr)
    nalloc_chunk_lifecycle_snapshot snapshot{};
    ASSERT_TRUE(nalloc_chunk_lifecycle_snapshot_read(record, &snapshot));
    lifecycle_before[index] = snapshot.raw;
  }

  ASSERT_EQ(abandon(&original, owner), NALLOC_OWNER_RECOVERY_OK);
  EXPECT_EQ(registry_state(0U), NALLOC_OWNER_REGISTRY_ABANDONED);
  std::uint16_t pending = 0U;
  ASSERT_TRUE(nalloc_abandoned_set_pending_count(nalloc_test_abandoned_set(0U),
                                                 record_count, &pending));
  EXPECT_EQ(pending, 1U);

  nalloc_page_arena restored{};
  nalloc_owner_token adopted = nalloc_owner_token_invalid();
  ASSERT_EQ(adopt(&restored, &adopted), NALLOC_OWNER_RECOVERY_OK);
  EXPECT_EQ(adopted.value, owner.value);
  EXPECT_EQ(restored.owner.value, owner.value);
  EXPECT_EQ(restored.chunk_count, original.chunk_count);
  EXPECT_EQ(restored.described_chunk_mask, original.described_chunk_mask);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&restored, &layout_));
  EXPECT_EQ(registry_state(0U), NALLOC_OWNER_REGISTRY_ACTIVE);

  for (std::size_t index = 0U; index < 2U; ++index) {
    std::uintptr_t address = 0U;
    ASSERT_TRUE(nalloc_geometry_layout_lifecycle_record_checked(
        &layout_, chunks[index], &address));
    // NOLINTBEGIN(performance-no-int-to-ptr)
    auto *const record =
        reinterpret_cast<nalloc_chunk_lifecycle_record *>(address);
    // NOLINTEND(performance-no-int-to-ptr)
    nalloc_chunk_lifecycle_snapshot snapshot{};
    ASSERT_TRUE(nalloc_chunk_lifecycle_snapshot_read(record, &snapshot));
    EXPECT_EQ(snapshot.raw, lifecycle_before[index]);
  }
}

TEST_F(OwnerRecoveryPlatform, DirectScanRecoversOwnerPausedBeforeSetSignal) {
  require_layout();
  nalloc_page_arena original{};
  const nalloc_owner_token owner = activate(0U, &original);
  static_cast<void>(acquire(&original, 23U));
  nalloc_owned_chunk_manifest *manifest = nullptr;
  ASSERT_EQ(
      nalloc_manifest_plane_prepare(&layout_, 0U, owner, backend_, &manifest)
          .outcome,
      NALLOC_METADATA_TRANSACTION_READY);
  ASSERT_TRUE(
      nalloc_owned_chunk_manifest_publish(manifest, &original, &layout_));
  ASSERT_EQ(nalloc_owner_registry_abandon(nalloc_test_owner_registry_record(0U),
                                          owner),
            NALLOC_OWNER_REGISTRY_OK);

  nalloc_page_arena restored{};
  nalloc_owner_token adopted{};
  ASSERT_EQ(adopt(&restored, &adopted), NALLOC_OWNER_RECOVERY_OK);
  EXPECT_EQ(adopted.value, owner.value);
  EXPECT_EQ(restored.entries[0].chunk.value, original.entries[0].chunk.value);
}

TEST_F(OwnerRecoveryPlatform, RestoresMaximumEightChunkArena) {
  require_layout();
  nalloc_page_arena original{};
  const nalloc_owner_token owner = activate(0U, &original);
  for (std::uint16_t index = 0U; index < NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
       ++index) {
    static_cast<void>(acquire(&original, index));
  }

  ASSERT_EQ(abandon(&original, owner), NALLOC_OWNER_RECOVERY_OK);
  nalloc_page_arena restored{};
  nalloc_owner_token adopted{};
  ASSERT_EQ(adopt(&restored, &adopted), NALLOC_OWNER_RECOVERY_OK);
  EXPECT_EQ(restored.chunk_count, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
  for (std::uint8_t index = 0U; index < restored.chunk_count; ++index) {
    EXPECT_EQ(restored.entries[index].chunk.value,
              original.entries[index].chunk.value);
    EXPECT_EQ(restored.entries[index].generation,
              original.entries[index].generation);
  }
}

TEST_F(OwnerRecoveryPlatform, PausedRemotePublisherDoesNotBlockAdoption) {
  require_layout();
  nalloc_page_arena original{};
  const nalloc_owner_token owner = activate(0U, &original);
  static_cast<void>(acquire(&original, 29U));
  ASSERT_EQ(abandon(&original, owner), NALLOC_OWNER_RECOVERY_OK);
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(0U);
  ASSERT_EQ(nalloc_owner_registry_publisher_acquire(record, owner),
            NALLOC_OWNER_REGISTRY_OK);

  nalloc_page_arena restored{};
  nalloc_owner_token adopted{};
  ASSERT_EQ(adopt(&restored, &adopted), NALLOC_OWNER_RECOVERY_OK);
  EXPECT_EQ(registry_state(0U), NALLOC_OWNER_REGISTRY_ACTIVE);
  EXPECT_EQ(nalloc_owner_registry_publisher_release(record, owner),
            NALLOC_OWNER_REGISTRY_OK);
}

TEST_F(OwnerRecoveryPlatform,
       AdoptionReconcilesDetachedReturnedRunBeforeReactivation) {
  require_layout();
  nalloc_page_arena original{};
  const nalloc_owner_token owner = activate(0U, &original);
  static_cast<void>(acquire(&original, 0U));
  const nalloc_page_id returned = publish_medium_return(&original, owner);
  ASSERT_EQ(abandon(&original, owner), NALLOC_OWNER_RECOVERY_OK);

  nalloc_page_arena restored{};
  nalloc_owner_token adopted{};
  ASSERT_EQ(adopt(&restored, &adopted), NALLOC_OWNER_RECOVERY_OK);
  EXPECT_EQ(registry_state(0U), NALLOC_OWNER_REGISTRY_ACTIVE);
  nalloc_run_head_snapshot snapshot{};
  ASSERT_TRUE(
      nalloc_run_head_snapshot_read(resolve_medium_run(returned), &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_AVAILABLE);
  nalloc_page_id reused = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_run(
      &restored, &layout_, 0U, NALLOC_RUN_HEAD_MIN_PAGES, &reused));
  EXPECT_EQ(reused.value, returned.value);
}

TEST_F(OwnerRecoveryPlatform,
       CorruptDetachedChainQuarantinesOnlyExactDomainAndReleasesOldLease) {
  require_layout();
  nalloc_page_arena original{};
  const nalloc_owner_token owner = activate(0U, &original);
  static_cast<void>(acquire(&original, 0U));
  const nalloc_page_id returned = publish_medium_return(&original, owner);
  nalloc_run_head_record *const record = resolve_medium_run(returned);
  nalloc_run_head_snapshot run{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(record, &run));
  ASSERT_TRUE(nalloc_run_head_returned_next_update(
      record, {run.owner, run.generation},
      nalloc_page_id_make(layout_.geometry.page_count)));
  ASSERT_EQ(abandon(&original, owner), NALLOC_OWNER_RECOVERY_OK);
  ASSERT_EQ(nalloc_owner_registry_publisher_acquire(
                nalloc_test_owner_registry_record(0U), owner),
            NALLOC_OWNER_REGISTRY_OK);

  nalloc_page_arena output{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &output, nalloc_owner_token_make(UINT32_C(888))));
  nalloc_owner_token adopted = nalloc_owner_token_make(UINT32_C(889));
  EXPECT_EQ(adopt(&output, &adopted), NALLOC_OWNER_RECOVERY_QUARANTINED);
  EXPECT_EQ(output.owner.value, 888U);
  EXPECT_EQ(adopted.value, 889U);
  EXPECT_EQ(registry_state(0U), NALLOC_OWNER_REGISTRY_QUARANTINED);
  EXPECT_TRUE(nalloc_owner_registry_is_canonical(
      nalloc_test_owner_registry_record(0U)));
  EXPECT_EQ(nalloc_owner_registry_publisher_acquire(
                nalloc_test_owner_registry_record(0U), owner),
            NALLOC_OWNER_REGISTRY_STATE_MISMATCH);
  ASSERT_EQ(nalloc_owner_registry_publisher_release(
                nalloc_test_owner_registry_record(0U), owner),
            NALLOC_OWNER_REGISTRY_OK);
  nalloc_owner_registry_snapshot registry{};
  ASSERT_TRUE(nalloc_owner_registry_snapshot_read(
      nalloc_test_owner_registry_record(0U), &registry));
  EXPECT_EQ(registry.publisher_count, 0U);
  EXPECT_TRUE(nalloc_owner_registry_is_canonical(
      nalloc_test_owner_registry_record(0U)));
}

TEST_F(OwnerRecoveryPlatform,
       GenerationMismatchRollsBackAndRepublishesAbandonedDomain) {
  require_layout();
  nalloc_page_arena original{};
  const nalloc_owner_token owner = activate(0U, &original);
  static_cast<void>(acquire(&original, 31U));
  ASSERT_EQ(abandon(&original, owner), NALLOC_OWNER_RECOVERY_OK);
  const std::uint64_t raw = first_manifest_entry();
  force_first_manifest_entry(raw + (UINT64_C(1) << 23U));

  nalloc_page_arena output{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &output, nalloc_owner_token_make(UINT32_C(999))));
  nalloc_owner_token token = nalloc_owner_token_make(UINT32_C(998));
  EXPECT_EQ(adopt(&output, &token), NALLOC_OWNER_RECOVERY_REJECTED);
  EXPECT_EQ(output.owner.value, 999U);
  EXPECT_EQ(token.value, 998U);
  EXPECT_EQ(registry_state(0U), NALLOC_OWNER_REGISTRY_ABANDONED);
  std::uint16_t pending = 0U;
  ASSERT_TRUE(nalloc_abandoned_set_pending_count(nalloc_test_abandoned_set(0U),
                                                 record_count, &pending));
  EXPECT_EQ(pending, 1U);
}

TEST_F(OwnerRecoveryPlatform,
       UncommittedForgedChunkIsRejectedBeforeMetadataDereference) {
  require_layout();
  nalloc_page_arena empty{};
  const nalloc_owner_token owner = activate(0U, &empty);
  ASSERT_EQ(abandon(&empty, owner), NALLOC_OWNER_RECOVERY_OK);
  const std::uint64_t forged = UINT64_C(37) | (UINT64_C(1) << 23U);
  force_first_manifest_entry(forged);

  nalloc_page_arena output{};
  nalloc_owner_token token{};
  EXPECT_EQ(adopt(&output, &token), NALLOC_OWNER_RECOVERY_REJECTED);
  EXPECT_EQ(registry_state(0U), NALLOC_OWNER_REGISTRY_ABANDONED);
}

TEST_F(OwnerRecoveryPlatform, EmptyAndInvalidRequestsPreserveOutputs) {
  require_layout();
  nalloc_page_arena output{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &output, nalloc_owner_token_make(UINT32_C(777))));
  nalloc_owner_token token = nalloc_owner_token_make(UINT32_C(778));
  EXPECT_EQ(adopt(&output, &token), NALLOC_OWNER_RECOVERY_NONE);
  EXPECT_EQ(output.owner.value, 777U);
  EXPECT_EQ(token.value, 778U);
  EXPECT_EQ(nalloc_owner_recovery_abandon(nullptr, nullptr, 0U, nullptr,
                                          nullptr, nullptr,
                                          nalloc_owner_token_invalid()),
            NALLOC_OWNER_RECOVERY_INVALID);
  EXPECT_EQ(nalloc_owner_recovery_try_adopt(nullptr, nullptr, 0U, nullptr, 0U,
                                            0U, nullptr, nullptr),
            NALLOC_OWNER_RECOVERY_INVALID);
}

} // namespace
