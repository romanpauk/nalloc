#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/owned_chunk_manifest.h"
#include "nalloc/internal/owner_registry.h"
#include "test-support/owned_chunk_manifests.h"
#include "test-support/owner_registry_records.h"

namespace {

constexpr std::uint32_t chunk_limit = UINT32_C(1) << 23U;

nalloc_geometry_layout
manifest_layout(std::uint32_t chunk_count = chunk_limit) {
  nalloc_geometry_layout layout{};
  layout.geometry.chunk_count = chunk_count;
  layout.geometry.page_count = UINT32_MAX;
  layout.page_size = NALLOC_MIN_PAGE_SIZE;
  return layout;
}

nalloc_page_arena populated_arena(nalloc_owner_token owner,
                                  std::uint8_t chunk_count) {
  nalloc_page_arena arena{};
  EXPECT_TRUE(nalloc_page_arena_initialize(&arena, owner));
  for (std::uint8_t index = 0U; index < chunk_count; ++index) {
    arena.entries[index] = {
        nalloc_chunk_id_make(static_cast<std::uint32_t>(17U + index * 29U)),
        static_cast<std::uint32_t>(31U + index * 37U),
    };
  }
  arena.chunk_count = chunk_count;
  arena.cursor =
      chunk_count == 0U ? 0U : static_cast<std::uint8_t>(chunk_count - 1U);
  arena.described_chunk_mask = static_cast<std::uint8_t>(
      UINT8_C(0xaa) & ((UINT16_C(1) << chunk_count) - UINT16_C(1)));
  arena.isolated_chunk_mask = static_cast<std::uint8_t>(
      UINT8_C(0x44) & ((UINT16_C(1) << chunk_count) - UINT16_C(1)));
  return arena;
}

nalloc_owned_chunk_manifest *reset_manifest(std::uint8_t index) {
  EXPECT_TRUE(nalloc_test_owned_chunk_manifest_reset(index));
  return nalloc_test_owned_chunk_manifest(index);
}

TEST(OwnedChunkManifest, UsesOnePointerFreeCacheLinePerDomain) {
  const nalloc_geometry_layout layout = manifest_layout();
  nalloc_owned_chunk_manifest *const manifest = reset_manifest(0U);
  EXPECT_EQ(nalloc_test_owned_chunk_manifest_size(),
            NALLOC_OWNED_CHUNK_MANIFEST_BYTES);
  EXPECT_EQ(nalloc_test_owned_chunk_manifest_alignment(), 64U);
  EXPECT_EQ(NALLOC_OWNED_CHUNK_MANIFEST_BYTES, 64U);
  EXPECT_EQ(NALLOC_OWNED_CHUNK_MANIFEST_CAPACITY, 8U);
  EXPECT_EQ((NALLOC_OWNED_CHUNK_MANIFEST_BYTES *
             NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX),
            262080U);
  EXPECT_EQ(NALLOC_MIN_PAGE_SIZE % NALLOC_OWNED_CHUNK_MANIFEST_BYTES, 0U);
  EXPECT_TRUE(nalloc_owned_chunk_manifest_is_canonical(manifest, &layout));
  std::uint8_t count = UINT8_MAX;
  EXPECT_TRUE(nalloc_owned_chunk_manifest_count(manifest, &layout, &count));
  EXPECT_EQ(count, 0U);
}

TEST(OwnedChunkManifest, RoundTripsAllEntriesAndLifecycleBits) {
  const nalloc_geometry_layout layout = manifest_layout();
  nalloc_owned_chunk_manifest *const manifest = reset_manifest(0U);
  const nalloc_owner_token owner = nalloc_owner_token_make(UINT32_C(123));
  const nalloc_page_arena original =
      populated_arena(owner, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
  ASSERT_TRUE(
      nalloc_owned_chunk_manifest_publish(manifest, &original, &layout));
  EXPECT_TRUE(nalloc_owned_chunk_manifest_is_canonical(manifest, &layout));

  nalloc_page_arena restored{};
  ASSERT_TRUE(
      nalloc_owned_chunk_manifest_restore(manifest, owner, &layout, &restored));
  EXPECT_TRUE(nalloc_page_arena_structure_is_canonical(&restored, &layout));
  EXPECT_EQ(restored.owner.value, owner.value);
  EXPECT_EQ(restored.chunk_count, original.chunk_count);
  EXPECT_EQ(restored.cursor, 0U);
  EXPECT_EQ(restored.described_chunk_mask, original.described_chunk_mask);
  EXPECT_EQ(restored.isolated_chunk_mask, original.isolated_chunk_mask);
  for (std::uint8_t index = 0U; index < original.chunk_count; ++index) {
    EXPECT_EQ(restored.entries[index].chunk.value,
              original.entries[index].chunk.value);
    EXPECT_EQ(restored.entries[index].generation,
              original.entries[index].generation);
  }
}

TEST(OwnedChunkManifest, PreservesMaximumChunkAndGenerationEncoding) {
  const nalloc_geometry_layout layout = manifest_layout();
  nalloc_owned_chunk_manifest *const manifest = reset_manifest(0U);
  const nalloc_owner_token owner = nalloc_owner_token_make(UINT32_C(456));
  nalloc_page_arena arena = populated_arena(owner, 1U);
  arena.entries[0] = {nalloc_chunk_id_make(chunk_limit - 1U),
                      NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX};
  arena.described_chunk_mask = UINT8_C(1);
  arena.isolated_chunk_mask = UINT8_C(1);
  ASSERT_TRUE(nalloc_owned_chunk_manifest_publish(manifest, &arena, &layout));
  std::uint64_t raw = 0U;
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_load_entry(0U, 0U, &raw));
  EXPECT_EQ(raw & (UINT64_C(1) << 52U), UINT64_C(1) << 52U);
  EXPECT_EQ(raw & (UINT64_C(1) << 53U), UINT64_C(1) << 53U);

  nalloc_page_arena restored{};
  ASSERT_TRUE(
      nalloc_owned_chunk_manifest_restore(manifest, owner, &layout, &restored));
  EXPECT_EQ(restored.entries[0].chunk.value, chunk_limit - 1U);
  EXPECT_EQ(restored.entries[0].generation,
            NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX);
  EXPECT_EQ(restored.described_chunk_mask, UINT8_C(1));
  EXPECT_EQ(restored.isolated_chunk_mask, UINT8_C(1));
}

TEST(OwnedChunkManifest, RepublishingShorterLifetimeClearsTrailingEntries) {
  const nalloc_geometry_layout layout = manifest_layout();
  nalloc_owned_chunk_manifest *const manifest = reset_manifest(0U);
  const nalloc_owner_token first_owner = nalloc_owner_token_make(UINT32_C(701));
  const nalloc_page_arena first = populated_arena(first_owner, 8U);
  ASSERT_TRUE(nalloc_owned_chunk_manifest_publish(manifest, &first, &layout));

  const nalloc_owner_token second_owner =
      nalloc_owner_token_make(UINT32_C(702));
  const nalloc_page_arena second = populated_arena(second_owner, 1U);
  ASSERT_TRUE(nalloc_owned_chunk_manifest_publish(manifest, &second, &layout));
  std::uint8_t count = 0U;
  ASSERT_TRUE(nalloc_owned_chunk_manifest_count(manifest, &layout, &count));
  EXPECT_EQ(count, 1U);
  for (std::uint8_t index = 1U; index < 8U; ++index) {
    std::uint64_t raw = UINT64_MAX;
    ASSERT_TRUE(nalloc_test_owned_chunk_manifest_load_entry(0U, index, &raw));
    EXPECT_EQ(raw, 0U);
  }
}

TEST(OwnedChunkManifest, RegistryReleasePublishesToAcquireAdopter) {
  const nalloc_geometry_layout layout = manifest_layout();
  nalloc_owned_chunk_manifest *const manifest = reset_manifest(0U);
  ASSERT_TRUE(nalloc_test_owner_registry_record_reset(0U));
  nalloc_owner_registry_record *const record =
      nalloc_test_owner_registry_record(0U);
  nalloc_owner_token owner{};
  ASSERT_EQ(nalloc_owner_registry_activate(record, 0U, &owner),
            NALLOC_OWNER_REGISTRY_OK);
  const nalloc_page_arena original = populated_arena(owner, 8U);
  std::atomic_bool restored_ok{false};
  nalloc_page_arena restored{};

  std::thread publisher([&] {
    ASSERT_TRUE(
        nalloc_owned_chunk_manifest_publish(manifest, &original, &layout));
    ASSERT_EQ(nalloc_owner_registry_abandon(record, owner),
              NALLOC_OWNER_REGISTRY_OK);
  });
  std::thread adopter([&] {
    bool observed = false;
    for (std::uint32_t attempt = 0U; attempt < UINT32_C(1000000); ++attempt) {
      nalloc_owner_registry_snapshot snapshot{};
      if (nalloc_owner_registry_snapshot_read(record, &snapshot) &&
          snapshot.state == NALLOC_OWNER_REGISTRY_ABANDONED) {
        observed = true;
        break;
      }
      std::this_thread::yield();
    }
    if (observed &&
        nalloc_owner_registry_begin_adoption(record, owner) ==
            NALLOC_OWNER_REGISTRY_OK &&
        nalloc_owned_chunk_manifest_restore(manifest, owner, &layout,
                                            &restored)) {
      restored_ok.store(true, std::memory_order_relaxed);
    }
  });
  publisher.join();
  adopter.join();

  ASSERT_TRUE(restored_ok.load(std::memory_order_relaxed));
  EXPECT_EQ(restored.owner.value, owner.value);
  EXPECT_EQ(restored.chunk_count, 8U);
  EXPECT_EQ(restored.described_chunk_mask, original.described_chunk_mask);
  EXPECT_EQ(restored.isolated_chunk_mask, original.isolated_chunk_mask);
}

TEST(OwnedChunkManifest, RejectsReservedBitsHolesDuplicatesAndBounds) {
  const nalloc_geometry_layout layout = manifest_layout(64U);
  nalloc_owned_chunk_manifest *const manifest = reset_manifest(0U);
  const nalloc_page_arena arena =
      populated_arena(nalloc_owner_token_make(UINT32_C(801)), 2U);
  ASSERT_TRUE(nalloc_owned_chunk_manifest_publish(manifest, &arena, &layout));
  std::uint64_t first = 0U;
  std::uint64_t second = 0U;
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_load_entry(0U, 0U, &first));
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_load_entry(0U, 1U, &second));

  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(
      0U, 0U, first | (UINT64_C(1) << 63U)));
  EXPECT_FALSE(nalloc_owned_chunk_manifest_is_canonical(manifest, &layout));
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(0U, 0U, first));
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(0U, 1U, 0U));
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(0U, 2U, second));
  EXPECT_FALSE(nalloc_owned_chunk_manifest_is_canonical(manifest, &layout));
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(0U, 1U, first));
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(0U, 2U, 0U));
  EXPECT_FALSE(nalloc_owned_chunk_manifest_is_canonical(manifest, &layout));
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(0U, 0U, 1U));
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(0U, 1U, 0U));
  EXPECT_FALSE(nalloc_owned_chunk_manifest_is_canonical(manifest, &layout));

  nalloc_page_arena out_of_bounds = arena;
  out_of_bounds.entries[1].chunk = nalloc_chunk_id_make(64U);
  EXPECT_FALSE(
      nalloc_owned_chunk_manifest_publish(manifest, &out_of_bounds, &layout));
}

TEST(OwnedChunkManifest, FailureLeavesManifestAndArenaOutputsUnchanged) {
  const nalloc_geometry_layout layout = manifest_layout();
  nalloc_owned_chunk_manifest *const manifest = reset_manifest(0U);
  const nalloc_page_arena valid =
      populated_arena(nalloc_owner_token_make(UINT32_C(901)), 1U);
  ASSERT_TRUE(nalloc_owned_chunk_manifest_publish(manifest, &valid, &layout));
  std::uint64_t before = 0U;
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_load_entry(0U, 0U, &before));
  nalloc_page_arena invalid = valid;
  invalid.entries[0].generation = 0U;
  EXPECT_FALSE(
      nalloc_owned_chunk_manifest_publish(manifest, &invalid, &layout));
  invalid = valid;
  invalid.padding[7] = UINT8_C(1);
  EXPECT_FALSE(
      nalloc_owned_chunk_manifest_publish(manifest, &invalid, &layout));
  std::uint64_t after = 0U;
  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_load_entry(0U, 0U, &after));
  EXPECT_EQ(after, before);

  ASSERT_TRUE(nalloc_test_owned_chunk_manifest_force_entry(
      0U, 0U, before | (UINT64_C(1) << 63U)));
  nalloc_page_arena output =
      populated_arena(nalloc_owner_token_make(UINT32_C(902)), 2U);
  EXPECT_FALSE(nalloc_owned_chunk_manifest_restore(
      manifest, nalloc_owner_token_make(UINT32_C(903)), &layout, &output));
  EXPECT_EQ(output.owner.value, 902U);
  EXPECT_EQ(output.chunk_count, 2U);
  EXPECT_FALSE(nalloc_owned_chunk_manifest_count(manifest, &layout, nullptr));
  EXPECT_FALSE(nalloc_owned_chunk_manifest_initialize(nullptr));
}

} // namespace
