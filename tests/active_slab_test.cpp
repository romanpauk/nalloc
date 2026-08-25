#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/active_slab.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t group_count = 1U;
constexpr std::uint32_t owner_value = 59U;

bool reset_claim_plane() {
  return nalloc_test_chunk_claim_group_reset(0U, nalloc_chunk_id_make(0U),
                                             NALLOC_CHUNK_CLAIM_CAPACITY) &&
         nalloc_test_chunk_claim_directory_reset(0U, group_count);
}

class ActiveSlabPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_active_slab_table_initialize(&table_)) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
    if (status_ != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(&arena_,
                                      nalloc_owner_token_make(owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    acquire_ = nalloc_page_arena_acquire_chunk(
        &arena_, nalloc_test_chunk_claim_directory(),
        nalloc_test_chunk_claim_groups(), group_count, &layout_, backend_, 0U,
        0U, group_count, &chunk);
  }

  void TearDown() override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_arena() {
    if (status_ != NALLOC_VM_OK || acquire_.outcome != NALLOC_PAGE_ARENA_OK) {
      GTEST_SKIP() << "platform could not prepare guarded G1 active slab";
    }
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_SYSTEM_ERROR};
  nalloc_page_arena_result acquire_{NALLOC_PAGE_ARENA_INVALID,
                                    NALLOC_VM_SYSTEM_ERROR};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_active_slab_table table_{};
};

TEST(ActiveSlab, TableIsExactAndInitializationUsesInvalidIds) {
  EXPECT_EQ(sizeof(nalloc_active_slab_table), 160U);
  EXPECT_FALSE(nalloc_active_slab_table_initialize(nullptr));
  nalloc_active_slab_table table{};
  ASSERT_TRUE(nalloc_active_slab_table_initialize(&table));
  for (const nalloc_page_id anchor : table.by_class) {
    EXPECT_FALSE(nalloc_page_id_is_valid(anchor));
  }
}

TEST_F(ActiveSlabPlatform, SlowCreateThenFastReusePreservesSelection) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x7171};
  std::uintptr_t unchanged = sentinel;
  EXPECT_TRUE(nalloc_active_slab_table_is_canonical(&table_, &layout_));
  EXPECT_FALSE(nalloc_active_slab_allocate_checked(
      &table_, &layout_, nalloc_owner_token_make(owner_value), size_class,
      &unchanged));
  EXPECT_EQ(unchanged, sentinel);

  table_.by_class[0] = nalloc_page_id_make(layout_.geometry.page_count);
  EXPECT_FALSE(nalloc_active_slab_table_is_canonical(&table_, &layout_));
  table_.by_class[0] = nalloc_page_id_invalid();

  std::uintptr_t first = 0U;
  ASSERT_EQ(nalloc_active_slab_allocate_slow(&table_, &arena_, &layout_,
                                             backend_, size_class, 0U, &first)
                .outcome,
            NALLOC_SLAB_OK);
  const nalloc_page_id anchor = table_.by_class[size_class.value];
  ASSERT_TRUE(nalloc_page_id_is_valid(anchor));
  EXPECT_FALSE(
      nalloc_active_slab_retire_empty(&table_, &arena_, &layout_, size_class));
  EXPECT_EQ(table_.by_class[size_class.value].value, anchor.value);
  ASSERT_TRUE(nalloc_slab_return_local_checked(
      &layout_, nalloc_owner_token_make(owner_value), first));

  std::uintptr_t reused = 0U;
  ASSERT_TRUE(nalloc_active_slab_allocate_unchecked(&table_, &layout_,
                                                    size_class, &reused));
  EXPECT_EQ(reused, first);
  EXPECT_EQ(table_.by_class[size_class.value].value, anchor.value);
  ASSERT_TRUE(nalloc_slab_return_local_checked(
      &layout_, nalloc_owner_token_make(owner_value), reused));
  EXPECT_TRUE(
      nalloc_active_slab_retire_empty(&table_, &arena_, &layout_, size_class));
  EXPECT_FALSE(nalloc_page_id_is_valid(table_.by_class[size_class.value]));
}

TEST_F(ActiveSlabPlatform, ExhaustionPublishesReplacementOnlyAfterSuccess) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  std::vector<std::uintptr_t> old_objects;
  old_objects.reserve(nalloc_size_class_slot_count(record));

  std::uintptr_t first = 0U;
  ASSERT_EQ(nalloc_active_slab_allocate_slow(&table_, &arena_, &layout_,
                                             backend_, size_class, 0U, &first)
                .outcome,
            NALLOC_SLAB_OK);
  old_objects.push_back(first);
  const nalloc_page_id old_anchor = table_.by_class[size_class.value];
  for (;;) {
    std::uintptr_t object = 0U;
    if (!nalloc_active_slab_allocate_unchecked(&table_, &layout_, size_class,
                                               &object)) {
      break;
    }
    old_objects.push_back(object);
  }
  ASSERT_EQ(old_objects.size(), nalloc_size_class_slot_count(record));

  constexpr std::uintptr_t sentinel = std::uintptr_t{0x5a5a};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_active_slab_allocate_slow(
                &table_, &arena_, &layout_, nullptr, size_class, 0U, &unchanged)
                .outcome,
            NALLOC_SLAB_INVALID);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(table_.by_class[size_class.value].value, old_anchor.value);

  std::uintptr_t replacement_object = 0U;
  ASSERT_EQ(nalloc_active_slab_allocate_slow(&table_, &arena_, &layout_,
                                             backend_, size_class, 0U,
                                             &replacement_object)
                .outcome,
            NALLOC_SLAB_OK);
  const nalloc_page_id replacement = table_.by_class[size_class.value];
  EXPECT_NE(replacement.value, old_anchor.value);

  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  for (const std::uintptr_t object : old_objects) {
    ASSERT_TRUE(nalloc_slab_return_local_checked(&layout_, owner, object));
  }
  ASSERT_TRUE(
      nalloc_slab_return_local_checked(&layout_, owner, replacement_object));
  EXPECT_TRUE(
      nalloc_slab_retire_empty(&arena_, &layout_, size_class, old_anchor));
  EXPECT_TRUE(
      nalloc_active_slab_retire_empty(&table_, &arena_, &layout_, size_class));
}

TEST_F(ActiveSlabPlatform, EveryClassCanOwnOneActiveSlab) {
  require_arena();
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::vector<std::uintptr_t> objects;
  objects.reserve(NALLOC_SIZE_CLASS_COUNT);
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_active_slab_allocate_slow(
                  &table_, &arena_, &layout_, backend_, size_class, 0U, &object)
                  .outcome,
              NALLOC_SLAB_OK)
        << "class " << static_cast<unsigned int>(value);
    objects.push_back(object);
  }
  EXPECT_TRUE(nalloc_active_slab_table_is_canonical(&table_, &layout_));
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    ASSERT_TRUE(
        nalloc_slab_return_local_checked(&layout_, owner, objects[value]));
    ASSERT_TRUE(nalloc_active_slab_retire_empty(&table_, &arena_, &layout_,
                                                size_class));
  }
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));
}

TEST_F(ActiveSlabPlatform, RandomSingleClassOperationsMatchLiveSetModel) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(0U);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::vector<std::uintptr_t> live;
  std::vector<nalloc_page_id> anchors;
  std::uint32_t random = UINT32_C(0x81f02d4b);
  auto next_random = [&random]() {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    return random;
  };

  for (std::size_t step = 0U; step < 5000U; ++step) {
    const bool allocate = live.empty() || (next_random() & 3U) != 0U;
    if (allocate) {
      std::uintptr_t object = 0U;
      if (!nalloc_active_slab_allocate_unchecked(&table_, &layout_, size_class,
                                                 &object)) {
        ASSERT_EQ(nalloc_active_slab_allocate_slow(&table_, &arena_, &layout_,
                                                   backend_, size_class, 0U,
                                                   &object)
                      .outcome,
                  NALLOC_SLAB_OK);
        const nalloc_page_id selected = table_.by_class[size_class.value];
        if (anchors.empty() || anchors.back().value != selected.value) {
          anchors.push_back(selected);
        }
      }
      EXPECT_EQ(std::find(live.begin(), live.end(), object), live.end());
      live.push_back(object);
    } else {
      const std::size_t index = next_random() % live.size();
      ASSERT_TRUE(
          nalloc_slab_return_local_checked(&layout_, owner, live[index]));
      live[index] = live.back();
      live.pop_back();
    }
  }

  for (const std::uintptr_t object : live) {
    ASSERT_TRUE(nalloc_slab_return_local_checked(&layout_, owner, object));
  }
  const nalloc_page_id active = table_.by_class[size_class.value];
  for (const nalloc_page_id anchor : anchors) {
    if (anchor.value != active.value) {
      ASSERT_TRUE(
          nalloc_slab_retire_empty(&arena_, &layout_, size_class, anchor));
    }
  }
  EXPECT_TRUE(
      nalloc_active_slab_retire_empty(&table_, &arena_, &layout_, size_class));
}

} // namespace
