#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor_span.h"

namespace {

class DescriptorSpan : public ::testing::Test {
protected:
  // Test dimensions deliberately mirror the independent geometry axes.
  // NOLINTBEGIN(bugprone-easily-swappable-parameters)
  void configure(std::size_t native_page_size = 4096U,
                 std::uint32_t page_count = 700U) {
    const std::size_t logical =
        static_cast<std::size_t>(page_count) * NALLOC_DESCRIPTOR_BYTES;
    std::size_t usable = 0U;
    ASSERT_TRUE(
        nalloc_size_align_up_checked(logical, native_page_size, &usable));
    storage_.assign(usable + native_page_size, std::byte{});
    std::uintptr_t base = 0U;
    ASSERT_TRUE(nalloc_uintptr_align_up_checked(
        reinterpret_cast<std::uintptr_t>(storage_.data()), native_page_size,
        &base));
    unsigned int page_shift = 0U;
    ASSERT_TRUE(nalloc_page_shift_from_size(native_page_size, &page_shift));

    layout_ = {};
    layout_.page_size = native_page_size;
    layout_.geometry.user_base = UINT64_C(0x100000000);
    layout_.geometry.descriptor_base = base;
    layout_.geometry.window_bytes = static_cast<std::uintptr_t>(page_count)
                                    << page_shift;
    layout_.geometry.descriptor_bytes = logical;
    layout_.geometry.page_count = page_count;
    layout_.geometry.chunk_count =
        (page_count + NALLOC_CHUNK_PAGES - 1U) / NALLOC_CHUNK_PAGES;
    layout_.geometry.page_shift = page_shift;
    layout_.geometry.profile = NALLOC_GEOMETRY_G1;
    layout_.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = base;
    layout_.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = usable;
  }
  // NOLINTEND(bugprone-easily-swappable-parameters)

  nalloc_page_descriptor page_run(std::uint32_t first, std::uint32_t count,
                                  std::uint8_t flags = 0U) {
    nalloc_page_descriptor descriptor{};
    EXPECT_TRUE(nalloc_page_descriptor_make_page_run(
        {nalloc_page_id_make(first), count, flags}, &descriptor));
    return descriptor;
  }

  nalloc_page_descriptor slab(std::uint16_t anchor, std::uint32_t owner = 17U) {
    nalloc_page_descriptor descriptor{};
    EXPECT_TRUE(nalloc_page_descriptor_make_slab(
        {nalloc_owner_token_make(owner), nalloc_chunk_page_id_make(anchor),
         nalloc_class_id_make(3U), 3U, 0U},
        &descriptor));
    return descriptor;
  }

  nalloc_page_descriptor descriptor_at(std::uint32_t page) {
    const std::uintptr_t address = nalloc_geometry_descriptor_unchecked(
        &layout_.geometry, nalloc_page_id_make(page));
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return *reinterpret_cast<nalloc_page_descriptor *>(address);
  }

  std::vector<std::byte> storage_;
  nalloc_geometry_layout layout_{};
};

TEST_F(DescriptorSpan, PublishesAndRetiresExactSlabSpan) {
  configure();
  const nalloc_page_id first = nalloc_page_id_make(32U);
  const nalloc_page_descriptor descriptor = slab(32U);
  ASSERT_TRUE(nalloc_descriptor_span_is_valid(&layout_, first, 8U, descriptor));
  ASSERT_TRUE(
      nalloc_descriptor_span_publish_checked(&layout_, first, 8U, descriptor));
  for (std::uint32_t page = 32U; page < 40U; ++page) {
    EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(page)),
              nalloc_page_descriptor_raw(descriptor));
  }
  EXPECT_TRUE(
      nalloc_descriptor_chunk_is_canonical(&layout_, nalloc_chunk_id_make(0U)));
  EXPECT_FALSE(
      nalloc_descriptor_chunk_is_unused(&layout_, nalloc_chunk_id_make(0U)));

  const nalloc_page_descriptor mismatch = slab(32U, 18U);
  EXPECT_FALSE(
      nalloc_descriptor_span_retire_checked(&layout_, first, 8U, mismatch));
  EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(39U)),
            nalloc_page_descriptor_raw(descriptor));
  ASSERT_TRUE(
      nalloc_descriptor_span_retire_checked(&layout_, first, 8U, descriptor));
  EXPECT_TRUE(
      nalloc_descriptor_chunk_is_unused(&layout_, nalloc_chunk_id_make(0U)));
}

TEST_F(DescriptorSpan, CoversWordAndWholeChunkBoundaries) {
  configure(4096U, NALLOC_CHUNK_PAGES);
  const nalloc_page_id first = nalloc_page_id_make(0U);
  const nalloc_page_descriptor descriptor =
      page_run(0U, NALLOC_CHUNK_PAGES, 9U);
  ASSERT_TRUE(nalloc_descriptor_span_publish_checked(
      &layout_, first, NALLOC_CHUNK_PAGES, descriptor));
  EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(0U)),
            nalloc_page_descriptor_raw(descriptor));
  EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(NALLOC_CHUNK_PAGES - 1U)),
            nalloc_page_descriptor_raw(descriptor));
  EXPECT_TRUE(
      nalloc_descriptor_chunk_is_canonical(&layout_, nalloc_chunk_id_make(0U)));
  EXPECT_TRUE(nalloc_descriptor_chunk_is_fully_committed(
      &layout_, nalloc_chunk_id_make(0U)));
  ASSERT_TRUE(nalloc_descriptor_span_retire_checked(
      &layout_, first, NALLOC_CHUNK_PAGES, descriptor));
  EXPECT_FALSE(nalloc_descriptor_chunk_is_fully_committed(
      &layout_, nalloc_chunk_id_make(0U)));
}

TEST_F(DescriptorSpan, TracksFreshRetainedMixedAndQuarantinedPagesExternally) {
  configure(4096U, NALLOC_CHUNK_PAGES);
  const nalloc_page_id first = nalloc_page_id_make(64U);
  constexpr std::uint16_t count = 16U;
  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_MIXED;
  ASSERT_TRUE(nalloc_descriptor_span_free_state_checked(&layout_, first, count,
                                                        &state));
  EXPECT_EQ(state, NALLOC_DESCRIPTOR_SPAN_FRESH);

  const nalloc_page_descriptor committed =
      page_run(first.value, count, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  ASSERT_TRUE(nalloc_descriptor_span_publish_checked(&layout_, first, count,
                                                     committed));
  ASSERT_TRUE(
      nalloc_descriptor_span_retire_checked(&layout_, first, count, committed));
  ASSERT_TRUE(nalloc_descriptor_span_free_state_checked(&layout_, first, count,
                                                        &state));
  EXPECT_EQ(state, NALLOC_DESCRIPTOR_SPAN_RETAINED);
  EXPECT_FALSE(
      nalloc_descriptor_chunk_is_unused(&layout_, nalloc_chunk_id_make(0U)));
  EXPECT_TRUE(
      nalloc_descriptor_chunk_is_inactive(&layout_, nalloc_chunk_id_make(0U)));

  const std::uintptr_t mixed = nalloc_geometry_descriptor_unchecked(
      &layout_.geometry, nalloc_page_id_make(first.value + 3U));
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  *reinterpret_cast<nalloc_page_descriptor *>(mixed) =
      nalloc_page_descriptor_unused();
  ASSERT_TRUE(nalloc_descriptor_span_free_state_checked(&layout_, first, count,
                                                        &state));
  EXPECT_EQ(state, NALLOC_DESCRIPTOR_SPAN_MIXED);
  ASSERT_TRUE(
      nalloc_descriptor_span_quarantine_checked(&layout_, first, count));
  EXPECT_FALSE(nalloc_descriptor_span_free_state_checked(&layout_, first, count,
                                                         &state));
  EXPECT_FALSE(
      nalloc_descriptor_chunk_is_inactive(&layout_, nalloc_chunk_id_make(0U)));
  EXPECT_TRUE(
      nalloc_descriptor_chunk_is_canonical(&layout_, nalloc_chunk_id_make(0U)));
}

TEST_F(DescriptorSpan, PublishesExactDecommitCompletionOrAbortState) {
  configure(4096U, NALLOC_CHUNK_PAGES);
  const nalloc_page_id first = nalloc_page_id_make(64U);
  constexpr std::uint16_t count = 16U;
  const nalloc_page_descriptor committed =
      page_run(first.value, count, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  ASSERT_TRUE(nalloc_descriptor_span_publish_checked(&layout_, first, count,
                                                     committed));
  ASSERT_TRUE(
      nalloc_descriptor_span_retire_checked(&layout_, first, count, committed));

  EXPECT_FALSE(nalloc_descriptor_span_finish_decommit_checked(
      &layout_, nalloc_page_id_make(first.value - 1U), count));
  EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(first.value)),
            NALLOC_PAGE_KIND_RETAINED);
  ASSERT_TRUE(nalloc_descriptor_span_finish_decommit_checked(&layout_, first,
                                                             count / 2U));
  for (std::uint32_t page = first.value; page < first.value + count / 2U;
       ++page) {
    EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(page)),
              NALLOC_PAGE_KIND_UNUSED);
  }
  ASSERT_TRUE(nalloc_descriptor_span_abort_decommit_checked(
      &layout_, nalloc_page_id_make(first.value + count / 2U), count / 2U));
  for (std::uint32_t page = first.value + count / 2U;
       page < first.value + count; ++page) {
    EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(page)),
              NALLOC_PAGE_KIND_QUARANTINED);
  }
  EXPECT_FALSE(
      nalloc_descriptor_span_abort_decommit_checked(&layout_, first, count));
}

TEST_F(DescriptorSpan, ResizesLiveRunAfterCompletePreflight) {
  configure(4096U, NALLOC_CHUNK_PAGES);
  const nalloc_page_id first = nalloc_page_id_make(64U);
  const nalloc_page_descriptor initial =
      page_run(first.value, 16U,
               NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED |
                   NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED);
  ASSERT_TRUE(
      nalloc_descriptor_span_publish_checked(&layout_, first, 16U, initial));

  const nalloc_page_descriptor grown =
      page_run(first.value, 24U, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  ASSERT_TRUE(nalloc_descriptor_span_resize_checked(&layout_, first, 16U,
                                                    initial, 24U, grown));
  for (std::uint32_t page = first.value; page < first.value + 24U; ++page) {
    EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(page)),
              nalloc_page_descriptor_raw(grown));
  }

  const nalloc_page_descriptor shrunk =
      page_run(first.value, 8U, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  ASSERT_TRUE(nalloc_descriptor_span_resize_checked(&layout_, first, 24U, grown,
                                                    8U, shrunk));
  for (std::uint32_t page = first.value; page < first.value + 8U; ++page) {
    EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(page)),
              nalloc_page_descriptor_raw(shrunk));
  }
  for (std::uint32_t page = first.value + 8U; page < first.value + 24U;
       ++page) {
    EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(page)),
              NALLOC_PAGE_KIND_RETAINED);
  }

  const nalloc_page_descriptor regrown =
      page_run(first.value, 12U, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  const std::uintptr_t corrupt = nalloc_geometry_descriptor_unchecked(
      &layout_.geometry, nalloc_page_id_make(first.value + 10U));
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  *reinterpret_cast<nalloc_page_descriptor *>(corrupt) = slab(10U);
  EXPECT_FALSE(nalloc_descriptor_span_resize_checked(&layout_, first, 8U,
                                                     shrunk, 12U, regrown));
  EXPECT_EQ(nalloc_page_descriptor_raw(descriptor_at(first.value)),
            nalloc_page_descriptor_raw(shrunk));
}

TEST_F(DescriptorSpan, SupportsLargeNativeMetadataPagesAndFinalChunks) {
  configure(std::size_t{64U} * 1024U, 700U);
  const nalloc_page_id first = nalloc_page_id_make(512U);
  const nalloc_page_descriptor descriptor = page_run(512U, 188U);
  ASSERT_TRUE(nalloc_descriptor_span_publish_checked(&layout_, first, 188U,
                                                     descriptor));
  EXPECT_TRUE(
      nalloc_descriptor_chunk_is_canonical(&layout_, nalloc_chunk_id_make(1U)));
  EXPECT_FALSE(nalloc_descriptor_span_publish_checked(
      &layout_, nalloc_page_id_make(511U), 2U, page_run(511U, 2U)));
  EXPECT_FALSE(nalloc_descriptor_span_is_valid(&layout_, first, 189U,
                                               page_run(512U, 189U)));
}

TEST_F(DescriptorSpan, RejectsMismatchAndDetectsIncompleteRunWithoutMutation) {
  configure();
  EXPECT_FALSE(nalloc_descriptor_span_is_valid(
      &layout_, nalloc_page_id_make(70U), 7U, page_run(71U, 7U)));
  EXPECT_FALSE(nalloc_descriptor_span_is_valid(
      &layout_, nalloc_page_id_make(70U), 7U, page_run(70U, 8U)));
  EXPECT_FALSE(nalloc_descriptor_span_is_valid(
      &layout_, nalloc_page_id_make(70U), 7U, slab(69U)));

  const nalloc_page_descriptor descriptor = page_run(64U, 16U);
  ASSERT_TRUE(nalloc_descriptor_span_publish_checked(
      &layout_, nalloc_page_id_make(64U), 16U, descriptor));
  const std::uintptr_t corrupt = nalloc_geometry_descriptor_unchecked(
      &layout_.geometry, nalloc_page_id_make(72U));
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  *reinterpret_cast<nalloc_page_descriptor *>(corrupt) =
      nalloc_page_descriptor_unused();
  EXPECT_FALSE(
      nalloc_descriptor_chunk_is_canonical(&layout_, nalloc_chunk_id_make(0U)));
  EXPECT_FALSE(nalloc_descriptor_span_retire_checked(
      &layout_, nalloc_page_id_make(64U), 16U, descriptor));
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor_at(64U)),
            NALLOC_PAGE_KIND_PAGE_RUN);
}

} // namespace
