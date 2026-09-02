#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_container.h"

namespace {

class PageContainerPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
    if (status_ != NALLOC_VM_OK) {
      return;
    }
    first_ = nalloc_page_id_make(0U);
    prepared_ = nalloc_page_container_prepare(
                    &layout_, backend_, nalloc_owner_token_make(1U), first_,
                    NALLOC_PAGE_CONTAINER_PAGES)
                    .outcome == NALLOC_METADATA_TRANSACTION_READY;
  }

  void TearDown() override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_container() {
    if (status_ != NALLOC_VM_OK || !prepared_) {
      GTEST_SKIP() << "platform could not prepare guarded page container";
    }
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_id first_{nalloc_page_id_invalid()};
  nalloc_vm_status status_{NALLOC_VM_UNSUPPORTED};
  bool prepared_{};
};

TEST(PageContainer, FreezesGeometryAndCompactRange) {
  EXPECT_EQ(NALLOC_PAGE_CONTAINER_CHUNKS, 8U);
  EXPECT_EQ(NALLOC_PAGE_CONTAINER_PAGES, 4096U);
  EXPECT_EQ(sizeof(nalloc_page_range), 8U);
}

TEST_F(PageContainerPlatform, ReservesLowHighAndAcrossChunkBoundary) {
  require_container();
  ASSERT_TRUE(nalloc_page_container_is_empty(&layout_, first_,
                                             NALLOC_PAGE_CONTAINER_PAGES));

  nalloc_page_range low{};
  ASSERT_TRUE(nalloc_page_container_reserve(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 511U, 1U, false, &low));
  EXPECT_EQ(low.first.value, first_.value);

  nalloc_page_range crossing{};
  ASSERT_TRUE(nalloc_page_container_reserve(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 4U, 1U, false, &crossing));
  EXPECT_EQ(crossing.first.value, first_.value + 511U);

  nalloc_page_range high{};
  ASSERT_TRUE(nalloc_page_container_reserve(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 32U, 16U, true, &high));
  EXPECT_EQ(high.first.value, first_.value + NALLOC_PAGE_CONTAINER_PAGES - 32U);
  EXPECT_EQ(high.first.value % 16U, 0U);

  EXPECT_TRUE(nalloc_page_container_return(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, crossing));
  EXPECT_FALSE(nalloc_page_container_return(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, crossing));
  EXPECT_TRUE(nalloc_page_container_return(&layout_, first_,
                                           NALLOC_PAGE_CONTAINER_PAGES, low));
  EXPECT_TRUE(nalloc_page_container_return(&layout_, first_,
                                           NALLOC_PAGE_CONTAINER_PAGES, high));
  EXPECT_TRUE(nalloc_page_container_is_empty(&layout_, first_,
                                             NALLOC_PAGE_CONTAINER_PAGES));
}

TEST_F(PageContainerPlatform, FailedCrossChunkReturnDoesNotPartiallyPublish) {
  require_container();
  nalloc_page_range block{};
  ASSERT_TRUE(nalloc_page_container_reserve(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 508U, 1U, false, &block));
  nalloc_page_range range{};
  ASSERT_TRUE(nalloc_page_container_reserve(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 8U, 1U, false, &range));
  ASSERT_EQ(range.first.value, first_.value + 508U);
  const nalloc_page_range prefix{range.first, 4U};
  ASSERT_TRUE(nalloc_page_container_return(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, prefix));
  EXPECT_FALSE(nalloc_page_container_return(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, range));

  nalloc_page_range observed{};
  ASSERT_TRUE(nalloc_page_container_reserve(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 4U, 1U, false, &observed));
  EXPECT_EQ(observed.first.value, range.first.value);
  EXPECT_TRUE(nalloc_page_container_return(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, observed));
  EXPECT_TRUE(nalloc_page_container_return(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES,
      {nalloc_page_id_make(range.first.value + 4U), 4U}));
  EXPECT_TRUE(nalloc_page_container_return(&layout_, first_,
                                           NALLOC_PAGE_CONTAINER_PAGES, block));
}

TEST_F(PageContainerPlatform, TailReservationConsumesOneMaximalAlignedEpoch) {
  require_container();
  nalloc_page_range low{};
  ASSERT_TRUE(nalloc_page_container_reserve(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 100U, 1U, false, &low));

  nalloc_page_range tail{};
  ASSERT_TRUE(nalloc_page_container_reserve_tail(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 32U, 16U, &tail));
  EXPECT_EQ(tail.first.value, first_.value + 100U);
  EXPECT_EQ(tail.page_count, NALLOC_PAGE_CONTAINER_PAGES - 100U);
  EXPECT_EQ((tail.first.value + tail.page_count - 32U) % 16U, 0U);

  nalloc_page_range unchanged{nalloc_page_id_make(7U), 11U};
  EXPECT_FALSE(nalloc_page_container_reserve_tail(
      &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, 1U, 1U, &unchanged));
  EXPECT_EQ(unchanged.first.value, 7U);
  EXPECT_EQ(unchanged.page_count, 11U);

  EXPECT_TRUE(nalloc_page_container_return(&layout_, first_,
                                           NALLOC_PAGE_CONTAINER_PAGES, tail));
  EXPECT_TRUE(nalloc_page_container_return(&layout_, first_,
                                           NALLOC_PAGE_CONTAINER_PAGES, low));
  EXPECT_TRUE(nalloc_page_container_is_empty(&layout_, first_,
                                             NALLOC_PAGE_CONTAINER_PAGES));
}

TEST_F(PageContainerPlatform, MatchesDeterministicRandomRangeModel) {
  require_container();
  std::vector<bool> available(
      static_cast<std::size_t>(NALLOC_PAGE_CONTAINER_PAGES), true);
  std::vector<nalloc_page_range> live;
  std::uint32_t random = UINT32_C(0x9e3779b9);
  const auto next_random = [&random] {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    return random;
  };

  for (std::uint32_t operation = 0U; operation < 4096U; ++operation) {
    if (!live.empty() && (next_random() & 3U) == 0U) {
      const std::size_t index = next_random() % live.size();
      const nalloc_page_range range = live[index];
      ASSERT_TRUE(nalloc_page_container_return(
          &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, range));
      for (std::uint32_t page = 0U; page < range.page_count; ++page) {
        available[range.first.value - first_.value + page] = true;
      }
      live[index] = live.back();
      live.pop_back();
      continue;
    }

    const std::uint32_t count = 1U + next_random() % 128U;
    const std::uint32_t alignment_pages = 1U << (next_random() % 7U);
    const bool high = (next_random() & 1U) != 0U;
    std::uint32_t expected = UINT32_MAX;
    for (std::uint32_t offset = 0U;
         offset + count <= NALLOC_PAGE_CONTAINER_PAGES; ++offset) {
      const std::uintptr_t address = nalloc_geometry_page_address(
          &layout_.geometry, nalloc_page_id_make(first_.value + offset));
      bool fits = address % (alignment_pages * layout_.page_size) == 0U;
      for (std::uint32_t page = 0U; page < count && fits; ++page) {
        fits = available[offset + page];
      }
      if (fits) {
        expected = offset;
        if (!high) {
          break;
        }
      }
    }

    nalloc_page_range range{};
    const bool reserved = nalloc_page_container_reserve(
        &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, count, alignment_pages,
        high, &range);
    ASSERT_EQ(reserved, expected != UINT32_MAX);
    if (reserved) {
      ASSERT_EQ(range.first.value, first_.value + expected);
      for (std::uint32_t page = 0U; page < count; ++page) {
        ASSERT_TRUE(available[expected + page]);
        available[expected + page] = false;
      }
      live.push_back(range);
    }
  }

  for (const nalloc_page_range range : live) {
    ASSERT_TRUE(nalloc_page_container_return(
        &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, range));
  }
  EXPECT_TRUE(nalloc_page_container_is_empty(&layout_, first_,
                                             NALLOC_PAGE_CONTAINER_PAGES));
}

} // namespace
