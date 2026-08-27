#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor.h"

static_assert(sizeof(nalloc_page_descriptor) == 8U);
static_assert(std::is_trivially_copyable_v<nalloc_page_descriptor>);

namespace {

TEST(PageDescriptor, GeneratedMasksCoverEachLayoutWithoutOverlap) {
  constexpr std::array<std::uint64_t, 6> slab_masks{
      NALLOC_DESCRIPTOR_KIND_MASK,        NALLOC_DESCRIPTOR_SLAB_CLASS_MASK,
      NALLOC_DESCRIPTOR_SLAB_ANCHOR_MASK, NALLOC_DESCRIPTOR_SLAB_OWNER_MASK,
      NALLOC_DESCRIPTOR_SLAB_SHAPE_MASK,  NALLOC_DESCRIPTOR_SLAB_FLAGS_MASK,
  };
  constexpr std::array<std::uint64_t, 4> span_masks{
      NALLOC_DESCRIPTOR_KIND_MASK,
      NALLOC_DESCRIPTOR_SPAN_ANCHOR_MASK,
      NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_MASK,
      NALLOC_DESCRIPTOR_SPAN_FLAGS_MASK,
  };

  for (std::size_t left = 0U; left < slab_masks.size(); ++left) {
    for (std::size_t right = left + 1U; right < slab_masks.size(); ++right) {
      EXPECT_EQ(slab_masks[left] & slab_masks[right], 0U);
    }
  }
  for (std::size_t left = 0U; left < span_masks.size(); ++left) {
    for (std::size_t right = left + 1U; right < span_masks.size(); ++right) {
      EXPECT_EQ(span_masks[left] & span_masks[right], 0U);
    }
  }
}

TEST(PageDescriptor, EncodesEverySlabFieldAtItsBoundaries) {
  constexpr std::array<std::uint8_t, 3> classes{0U, 31U, 63U};
  constexpr std::array<std::uint16_t, 3> anchors{0U, 255U, 511U};
  constexpr std::array<std::uint32_t, 3> owners{0U, UINT32_C(0x89abcdef),
                                                UINT32_MAX - 1U};
  constexpr std::array<std::uint8_t, 3> shapes{0U, 63U, 127U};
  constexpr std::array<std::uint8_t, 3> flags{0U, 31U, 63U};

  for (const std::uint8_t size_class : classes) {
    for (const std::uint16_t anchor : anchors) {
      for (const std::uint32_t owner : owners) {
        for (const std::uint8_t shape : shapes) {
          for (const std::uint8_t value_flags : flags) {
            const nalloc_slab_descriptor_fields fields{
                nalloc_owner_token_make(owner),
                nalloc_chunk_page_id_make(anchor),
                nalloc_class_id_make(size_class),
                shape,
                value_flags,
            };
            nalloc_page_descriptor descriptor =
                nalloc_page_descriptor_internal_guard();
            ASSERT_TRUE(nalloc_page_descriptor_make_slab(fields, &descriptor));
            EXPECT_EQ(nalloc_page_descriptor_kind(descriptor),
                      NALLOC_PAGE_KIND_SLAB);
            EXPECT_EQ(nalloc_page_descriptor_slab_class(descriptor).value,
                      size_class);
            EXPECT_EQ(nalloc_page_descriptor_slab_anchor(descriptor).value,
                      anchor);
            EXPECT_EQ(nalloc_page_descriptor_slab_owner(descriptor).value,
                      owner);
            EXPECT_EQ(nalloc_page_descriptor_slab_shape(descriptor), shape);
            EXPECT_EQ(nalloc_page_descriptor_slab_flags(descriptor),
                      value_flags);
            EXPECT_TRUE(nalloc_page_descriptor_is_canonical(descriptor));
          }
        }
      }
    }
  }
}

TEST(PageDescriptor, FreezesTheGeneratedNumericEncoding) {
  const nalloc_slab_descriptor_fields slab_fields{
      nalloc_owner_token_make(UINT32_C(0x12345678)),
      nalloc_chunk_page_id_make(341U),
      nalloc_class_id_make(39U),
      91U,
      45U,
  };
  nalloc_page_descriptor descriptor{};
  ASSERT_TRUE(nalloc_page_descriptor_make_slab(slab_fields, &descriptor));
  EXPECT_EQ(descriptor.bits, UINT64_C(0xb6d891a2b3c55671));

  ASSERT_TRUE(nalloc_page_descriptor_make_large(
      {nalloc_page_id_make(UINT32_C(0x12345678)), UINT8_C(0xa5)}, &descriptor));
  EXPECT_EQ(descriptor.bits, UINT64_C(0xa500000123456783));
}

TEST(PageDescriptor, RejectsOutOfRangeSlabFieldsWithoutChangingOutput) {
  const nalloc_page_descriptor unchanged =
      nalloc_page_descriptor_from_raw(UINT64_C(0x123456789abcdef0));
  nalloc_page_descriptor descriptor = unchanged;
  nalloc_slab_descriptor_fields fields{nalloc_owner_token_make(7U),
                                       nalloc_chunk_page_id_make(511U),
                                       nalloc_class_id_make(63U), 127U, 63U};

  fields.size_class = nalloc_class_id_make(64U);
  EXPECT_FALSE(nalloc_page_descriptor_make_slab(fields, &descriptor));
  EXPECT_EQ(descriptor.bits, unchanged.bits);
  fields.size_class = nalloc_class_id_make(63U);
  fields.anchor = nalloc_chunk_page_id_make(512U);
  EXPECT_FALSE(nalloc_page_descriptor_make_slab(fields, &descriptor));
  fields.anchor = nalloc_chunk_page_id_make(511U);
  fields.owner = nalloc_owner_token_invalid();
  EXPECT_FALSE(nalloc_page_descriptor_make_slab(fields, &descriptor));
  fields.owner = nalloc_owner_token_make(7U);
  fields.shape_id = 128U;
  EXPECT_FALSE(nalloc_page_descriptor_make_slab(fields, &descriptor));
  fields.shape_id = 127U;
  fields.flags = 64U;
  EXPECT_FALSE(nalloc_page_descriptor_make_slab(fields, &descriptor));
  EXPECT_FALSE(nalloc_page_descriptor_make_slab(fields, nullptr));
  EXPECT_EQ(descriptor.bits, unchanged.bits);
}

TEST(PageDescriptor, EncodesExternalLargeRouting) {
  constexpr std::array<std::uint32_t, 3> anchors{0U, UINT32_C(0x89abcdef),
                                                 UINT32_MAX - 1U};
  constexpr std::array<std::uint8_t, 3> flags{0U, 127U, 255U};

  for (const std::uint32_t anchor : anchors) {
    for (const std::uint8_t value_flags : flags) {
      const nalloc_large_descriptor_fields large_fields{
          nalloc_page_id_make(anchor), value_flags};
      nalloc_page_descriptor descriptor{};
      EXPECT_TRUE(nalloc_page_descriptor_make_large(large_fields, &descriptor));
      EXPECT_EQ(nalloc_page_descriptor_kind(descriptor),
                NALLOC_PAGE_KIND_LARGE);
      EXPECT_EQ(nalloc_page_descriptor_span_anchor(descriptor).value, anchor);
      EXPECT_EQ(nalloc_page_descriptor_span_page_count(descriptor), 0U);
      EXPECT_EQ(nalloc_page_descriptor_span_flags(descriptor), value_flags);
      EXPECT_TRUE(nalloc_page_descriptor_is_canonical(descriptor));
    }
  }
}

TEST(PageDescriptor, EncodesPreparedVariableRunBoundaries) {
  constexpr std::array<std::uint32_t, 4U> page_counts{
      1U, 9U, 512U, NALLOC_PREPARED_RUN_PAGE_COUNT_MAX};
  constexpr std::array<std::uint64_t, 3U> requested_sizes{
      1U, UINT32_MAX, UINT64_C(0x100000000)};
  constexpr std::array<std::uint8_t, 2U> flags{
      NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED,
      NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED |
          NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED};
  for (const std::uint32_t page_count : page_counts) {
    for (const std::uint64_t requested_size : requested_sizes) {
      for (const std::uint8_t value_flags : flags) {
        nalloc_page_descriptor descriptor{};
        ASSERT_TRUE(nalloc_page_descriptor_make_prepared_run(
            {requested_size, page_count, value_flags}, &descriptor));
        EXPECT_EQ(nalloc_page_descriptor_kind(descriptor),
                  NALLOC_PAGE_KIND_PREPARED_RUN);
        EXPECT_EQ(nalloc_page_descriptor_prepared_run_page_count(descriptor),
                  page_count);
        EXPECT_EQ(
            nalloc_page_descriptor_prepared_run_requested_size(descriptor),
            requested_size);
        EXPECT_EQ(nalloc_page_descriptor_prepared_run_flags(descriptor),
                  value_flags);
        EXPECT_TRUE(nalloc_page_descriptor_is_canonical(descriptor));
      }
    }
  }
}

TEST(PageDescriptor, RejectsInvalidPreparedVariableRunsWithoutChangingOutput) {
  const nalloc_page_descriptor unchanged =
      nalloc_page_descriptor_from_raw(UINT64_C(0x123456789abcdef0));
  nalloc_page_descriptor descriptor = unchanged;
  nalloc_prepared_run_descriptor_fields fields{
      1U, 0U, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED};
  EXPECT_FALSE(nalloc_page_descriptor_make_prepared_run(fields, &descriptor));
  fields.page_count = NALLOC_PREPARED_RUN_PAGE_COUNT_MAX + 1U;
  EXPECT_FALSE(nalloc_page_descriptor_make_prepared_run(fields, &descriptor));
  fields.page_count = 1U;
  fields.requested_size = 0U;
  EXPECT_FALSE(nalloc_page_descriptor_make_prepared_run(fields, &descriptor));
  fields.requested_size = UINT64_C(0x100000001);
  EXPECT_FALSE(nalloc_page_descriptor_make_prepared_run(fields, &descriptor));
  fields.requested_size = 1U;
  fields.flags = 0U;
  ASSERT_TRUE(nalloc_page_descriptor_make_prepared_run(fields, &descriptor));
  EXPECT_FALSE(nalloc_page_descriptor_is_canonical(descriptor));
  fields.flags = UINT8_C(4);
  descriptor = unchanged;
  EXPECT_FALSE(nalloc_page_descriptor_make_prepared_run(fields, &descriptor));
  EXPECT_EQ(descriptor.bits, unchanged.bits);
}

TEST(PageDescriptor, RejectsInvalidLargeDescriptorsWithoutChangingOutput) {
  const nalloc_page_descriptor unchanged =
      nalloc_page_descriptor_from_raw(UINT64_C(0x123456789abcdef0));
  nalloc_page_descriptor descriptor = unchanged;
  const nalloc_large_descriptor_fields invalid_large{nalloc_page_id_invalid(),
                                                     0U};
  EXPECT_FALSE(nalloc_page_descriptor_make_large(invalid_large, &descriptor));
  EXPECT_FALSE(nalloc_page_descriptor_make_large(invalid_large, nullptr));
  EXPECT_EQ(descriptor.bits, unchanged.bits);
}

TEST(PageDescriptor, AcceptsOnlyCanonicalKindRepresentations) {
  EXPECT_TRUE(
      nalloc_page_descriptor_is_canonical(nalloc_page_descriptor_unused()));
  EXPECT_TRUE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_internal_guard()));
  EXPECT_TRUE(
      nalloc_page_descriptor_is_canonical(nalloc_page_descriptor_retained()));
  EXPECT_TRUE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_quarantined()));
  EXPECT_TRUE(nalloc_page_descriptor_is_free(nalloc_page_descriptor_unused()));
  EXPECT_TRUE(
      nalloc_page_descriptor_is_free(nalloc_page_descriptor_retained()));
  EXPECT_FALSE(
      nalloc_page_descriptor_is_free(nalloc_page_descriptor_quarantined()));
  EXPECT_FALSE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_from_raw(UINT64_C(0x10))));
  EXPECT_FALSE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_from_raw(UINT64_C(0x14))));

  for (std::uint8_t kind = 7U; kind < 16U; ++kind) {
    EXPECT_FALSE(nalloc_page_descriptor_is_canonical(
        nalloc_page_descriptor_from_raw(kind)));
  }
  EXPECT_FALSE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_from_raw(UINT64_MAX)));

  const std::uint64_t invalid_slab_owner =
      NALLOC_PAGE_KIND_SLAB | (static_cast<std::uint64_t>(UINT32_MAX)
                               << NALLOC_DESCRIPTOR_SLAB_OWNER_SHIFT);
  EXPECT_FALSE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_from_raw(invalid_slab_owner)));

  const std::uint64_t retired_run_encoding =
      UINT64_C(2) | (UINT64_C(7) << NALLOC_DESCRIPTOR_SPAN_ANCHOR_SHIFT);
  EXPECT_FALSE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_from_raw(retired_run_encoding)));

  const std::uint64_t invalid_large_anchor =
      NALLOC_PAGE_KIND_LARGE | (static_cast<std::uint64_t>(UINT32_MAX)
                                << NALLOC_DESCRIPTOR_SPAN_ANCHOR_SHIFT);
  EXPECT_FALSE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_from_raw(invalid_large_anchor)));

  const std::uint64_t nonzero_large_count =
      NALLOC_PAGE_KIND_LARGE |
      (UINT64_C(7) << NALLOC_DESCRIPTOR_SPAN_ANCHOR_SHIFT) |
      (UINT64_C(1) << NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_SHIFT);
  EXPECT_FALSE(nalloc_page_descriptor_is_canonical(
      nalloc_page_descriptor_from_raw(nonzero_large_count)));
}

TEST(PageDescriptor, RoundTripsDeterministicRandomSlabRoutingFields) {
  std::uint64_t random = UINT64_C(0x9e3779b97f4a7c15);
  for (std::size_t iteration = 0U; iteration < 100000U; ++iteration) {
    random ^= random << 13U;
    random ^= random >> 7U;
    random ^= random << 17U;
    std::uint32_t owner = static_cast<std::uint32_t>(random >> 19U);
    if (owner == UINT32_MAX) {
      owner = 0U;
    }
    const nalloc_slab_descriptor_fields fields{
        nalloc_owner_token_make(owner),
        nalloc_chunk_page_id_make(static_cast<std::uint16_t>(
            random & NALLOC_DESCRIPTOR_SLAB_ANCHOR_VALUE_MASK)),
        nalloc_class_id_make(static_cast<std::uint8_t>(
            random & NALLOC_DESCRIPTOR_SLAB_CLASS_VALUE_MASK)),
        static_cast<std::uint8_t>((random >> 9U) &
                                  NALLOC_DESCRIPTOR_SLAB_SHAPE_VALUE_MASK),
        static_cast<std::uint8_t>((random >> 27U) &
                                  NALLOC_DESCRIPTOR_SLAB_FLAGS_VALUE_MASK),
    };
    nalloc_page_descriptor descriptor{};
    ASSERT_TRUE(nalloc_page_descriptor_make_slab(fields, &descriptor));
    EXPECT_EQ(nalloc_page_descriptor_slab_class(descriptor).value,
              fields.size_class.value);
    EXPECT_EQ(nalloc_page_descriptor_slab_anchor(descriptor).value,
              fields.anchor.value);
    EXPECT_EQ(nalloc_page_descriptor_slab_owner(descriptor).value,
              fields.owner.value);
    EXPECT_EQ(nalloc_page_descriptor_slab_shape(descriptor), fields.shape_id);
    EXPECT_EQ(nalloc_page_descriptor_slab_flags(descriptor), fields.flags);
  }
}

} // namespace
