#include <cstdint>
#include <type_traits>

#include <gtest/gtest.h>

#include "nalloc/internal/id.h"

static_assert(sizeof(nalloc_page_id) == sizeof(std::uint32_t));
static_assert(sizeof(nalloc_chunk_id) == sizeof(std::uint32_t));
static_assert(sizeof(nalloc_owner_token) == sizeof(std::uint32_t));
static_assert(sizeof(nalloc_slot_id) == sizeof(std::uint16_t));
static_assert(sizeof(nalloc_chunk_page_id) == sizeof(std::uint16_t));
static_assert(sizeof(nalloc_class_id) == sizeof(std::uint8_t));
static_assert(sizeof(nalloc_extent_id) == sizeof(std::uint16_t));
static_assert(sizeof(nalloc_extent_class_id) == sizeof(std::uint8_t));
static_assert(sizeof(nalloc_extent_group_id) == sizeof(std::uint16_t));
static_assert(!std::is_same_v<nalloc_page_id, nalloc_chunk_id>);
static_assert(!std::is_same_v<nalloc_page_id, nalloc_owner_token>);
static_assert(!std::is_same_v<nalloc_slot_id, nalloc_class_id>);
static_assert(!std::is_same_v<nalloc_slot_id, nalloc_chunk_page_id>);
static_assert(!std::is_same_v<nalloc_slot_id, nalloc_extent_id>);
static_assert(!std::is_same_v<nalloc_class_id, nalloc_extent_class_id>);
static_assert(!std::is_same_v<nalloc_extent_id, nalloc_extent_group_id>);

TEST(CompactId, KeepsSentinelsExplicitAndTypeSpecific) {
  const nalloc_page_id page = nalloc_page_id_make(17U);
  const nalloc_chunk_id chunk = nalloc_chunk_id_make(17U);
  const nalloc_owner_token owner = nalloc_owner_token_make(17U);
  const nalloc_slot_id slot = nalloc_slot_id_make(17U);
  const nalloc_chunk_page_id chunk_page = nalloc_chunk_page_id_make(17U);
  const nalloc_class_id size_class = nalloc_class_id_make(17U);
  const nalloc_extent_id extent = nalloc_extent_id_make(17U);
  const nalloc_extent_class_id extent_class = nalloc_extent_class_id_make(17U);
  const nalloc_extent_group_id extent_group = nalloc_extent_group_id_make(17U);

  EXPECT_TRUE(nalloc_page_id_is_valid(page));
  EXPECT_TRUE(nalloc_chunk_id_is_valid(chunk));
  EXPECT_TRUE(nalloc_owner_token_is_valid(owner));
  EXPECT_TRUE(nalloc_slot_id_is_valid(slot));
  EXPECT_TRUE(nalloc_chunk_page_id_is_valid(chunk_page));
  EXPECT_TRUE(nalloc_class_id_is_valid(size_class));
  EXPECT_TRUE(nalloc_extent_id_is_valid(extent));
  EXPECT_TRUE(nalloc_extent_class_id_is_valid(extent_class));
  EXPECT_TRUE(nalloc_extent_group_id_is_valid(extent_group));
  EXPECT_FALSE(nalloc_page_id_is_valid(nalloc_page_id_invalid()));
  EXPECT_FALSE(nalloc_chunk_id_is_valid(nalloc_chunk_id_invalid()));
  EXPECT_FALSE(nalloc_owner_token_is_valid(nalloc_owner_token_invalid()));
  EXPECT_FALSE(nalloc_slot_id_is_valid(nalloc_slot_id_invalid()));
  EXPECT_FALSE(nalloc_chunk_page_id_is_valid(nalloc_chunk_page_id_invalid()));
  EXPECT_FALSE(nalloc_class_id_is_valid(nalloc_class_id_invalid()));
  EXPECT_FALSE(nalloc_extent_id_is_valid(nalloc_extent_id_invalid()));
  EXPECT_FALSE(
      nalloc_extent_class_id_is_valid(nalloc_extent_class_id_invalid()));
  EXPECT_FALSE(
      nalloc_extent_group_id_is_valid(nalloc_extent_group_id_invalid()));
}

TEST(CompactId, ComparesWithoutExposingPointerIdentity) {
  EXPECT_TRUE(
      nalloc_page_id_equal(nalloc_page_id_make(9U), nalloc_page_id_make(9U)));
  EXPECT_FALSE(
      nalloc_page_id_equal(nalloc_page_id_make(9U), nalloc_page_id_make(10U)));
  EXPECT_TRUE(nalloc_chunk_id_equal(nalloc_chunk_id_make(9U),
                                    nalloc_chunk_id_make(9U)));
  EXPECT_TRUE(nalloc_owner_token_equal(nalloc_owner_token_make(9U),
                                       nalloc_owner_token_make(9U)));
}
