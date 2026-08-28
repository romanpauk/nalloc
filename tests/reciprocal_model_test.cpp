#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "experiments/reciprocals/reciprocal_model.h"
#include "experiments/size_classes/size_class_model.h"

namespace {

constexpr std::array<nalloc_size_class_profile, 2> kRetainedProfiles{
    NALLOC_SIZE_CLASS_PROFILE_40,
    NALLOC_SIZE_CLASS_PROFILE_48,
};

TEST(ReciprocalModel, GeneratesCeilingQ32Multipliers) {
  constexpr std::array<std::uint32_t, 8> divisors{
      16U, 48U, 80U, 192U, 320U, 768U, 4096U, 32768U,
  };
  constexpr std::uint64_t scale = std::uint64_t{1} << 32U;

  for (const std::uint32_t divisor : divisors) {
    nalloc_reciprocal_u32 reciprocal{};
    ASSERT_TRUE(nalloc_reciprocal_generate(divisor, &reciprocal));
    EXPECT_EQ(reciprocal.divisor, divisor);
    EXPECT_EQ(reciprocal.multiplier, (scale + divisor - 1U) / divisor);
  }

  nalloc_reciprocal_u32 reciprocal{};
  EXPECT_FALSE(nalloc_reciprocal_generate(0U, &reciprocal));
  EXPECT_FALSE(nalloc_reciprocal_generate(15U, &reciprocal));
  EXPECT_FALSE(nalloc_reciprocal_generate(32769U, &reciprocal));
  EXPECT_FALSE(nalloc_reciprocal_generate(16U, nullptr));
}

TEST(ReciprocalModel, MatchesDivisionAcrossEveryRetainedSlabOffset) {
  for (const nalloc_size_class_profile profile : kRetainedProfiles) {
    nalloc_size_class_candidate candidate{};
    ASSERT_TRUE(nalloc_size_class_generate(profile, &candidate));

    for (std::uint8_t class_id = 0; class_id < candidate.count; ++class_id) {
      const std::uint32_t class_size = candidate.sizes[class_id];
      nalloc_small_slab_shape shape{};
      ASSERT_TRUE(nalloc_small_slab_shape_search(class_size,
                                                 NALLOC_SHAPE_PACKED, &shape));
      const std::uint32_t slab_bytes =
          static_cast<std::uint32_t>(shape.slab_pages) *
          NALLOC_SHAPE_PAGE_BYTES;
      nalloc_reciprocal_u32 reciprocal{};
      ASSERT_TRUE(nalloc_reciprocal_generate(class_size, &reciprocal));

      for (std::uint32_t offset = 0; offset < slab_bytes; ++offset) {
        const nalloc_reciprocal_result result =
            nalloc_reciprocal_divide(reciprocal, offset);
        ASSERT_EQ(result.quotient, offset / class_size)
            << "profile=" << static_cast<unsigned int>(profile)
            << " class=" << static_cast<unsigned int>(class_id)
            << " offset=" << offset;
        ASSERT_EQ(result.remainder, offset % class_size)
            << "profile=" << static_cast<unsigned int>(profile)
            << " class=" << static_cast<unsigned int>(class_id)
            << " offset=" << offset;
        ASSERT_EQ(nalloc_reciprocal_quotient_bounded(reciprocal, offset),
                  offset / class_size)
            << "profile=" << static_cast<unsigned int>(profile)
            << " class=" << static_cast<unsigned int>(class_id)
            << " offset=" << offset;
        EXPECT_FALSE(result.corrected);
      }
    }
  }
}

TEST(ReciprocalModel, OneCorrectionHandlesTheGeneralUnsignedDomain) {
  constexpr std::array<std::uint32_t, 8> divisors{
      16U, 48U, 80U, 192U, 320U, 768U, 4096U, 32768U,
  };

  std::uint32_t correction_count = 0U;
  for (const std::uint32_t divisor : divisors) {
    nalloc_reciprocal_u32 reciprocal{};
    ASSERT_TRUE(nalloc_reciprocal_generate(divisor, &reciprocal));
    std::uint32_t random_state = 1U;
    for (std::uint32_t iteration = 0U; iteration < 100000U; ++iteration) {
      random_state = random_state * UINT32_C(1664525) + UINT32_C(1013904223);
      const nalloc_reciprocal_result result =
          nalloc_reciprocal_divide(reciprocal, random_state);
      ASSERT_EQ(result.quotient, random_state / divisor);
      ASSERT_EQ(result.remainder, random_state % divisor);
      correction_count += result.corrected ? 1U : 0U;
    }

    const nalloc_reciprocal_result maximum = nalloc_reciprocal_divide(
        reciprocal, std::numeric_limits<std::uint32_t>::max());
    EXPECT_EQ(maximum.quotient,
              std::numeric_limits<std::uint32_t>::max() / divisor);
    EXPECT_EQ(maximum.remainder,
              std::numeric_limits<std::uint32_t>::max() % divisor);
  }
  EXPECT_GT(correction_count, 0U);
}

TEST(ReciprocalModel, AcceptsOnlyExactLiveSlotStarts) {
  constexpr std::uintptr_t slab_base = std::uintptr_t{0x10000000};

  for (const nalloc_size_class_profile profile : kRetainedProfiles) {
    nalloc_size_class_candidate candidate{};
    ASSERT_TRUE(nalloc_size_class_generate(profile, &candidate));

    for (std::uint8_t class_id = 0; class_id < candidate.count; ++class_id) {
      const std::uint32_t class_size = candidate.sizes[class_id];
      nalloc_small_slab_shape shape{};
      ASSERT_TRUE(nalloc_small_slab_shape_search(class_size,
                                                 NALLOC_SHAPE_PACKED, &shape));
      const std::uint32_t slab_bytes =
          static_cast<std::uint32_t>(shape.slab_pages) *
          NALLOC_SHAPE_PAGE_BYTES;
      nalloc_reciprocal_u32 reciprocal{};
      ASSERT_TRUE(nalloc_reciprocal_generate(class_size, &reciprocal));

      for (std::uint32_t offset = 0; offset < slab_bytes; ++offset) {
        std::uint16_t slot = std::numeric_limits<std::uint16_t>::max();
        const bool valid = nalloc_slot_try_from_address(
            reciprocal, slab_base, slab_base + offset, slab_bytes,
            shape.slot_count, &slot);
        const bool expected =
            offset % class_size == 0U && offset / class_size < shape.slot_count;
        ASSERT_EQ(valid, expected)
            << "profile=" << static_cast<unsigned int>(profile)
            << " class=" << static_cast<unsigned int>(class_id)
            << " offset=" << offset;
        if (expected) {
          EXPECT_EQ(slot, offset / class_size);
        }
      }
    }
  }
}

TEST(ReciprocalModel, ChecksBoundsBeforeAddressSubtraction) {
  nalloc_reciprocal_u32 reciprocal{};
  ASSERT_TRUE(nalloc_reciprocal_generate(64U, &reciprocal));
  constexpr std::uintptr_t slab_base = std::uintptr_t{0x20000000};
  constexpr std::uintptr_t last_slot_offset = std::uintptr_t{63} * 64U;
  constexpr std::uint32_t slab_bytes = 4096U;
  std::uint16_t slot = 99U;

  EXPECT_FALSE(nalloc_slot_try_from_address(
      reciprocal, slab_base, slab_base - 1U, slab_bytes, 64U, &slot));
  EXPECT_FALSE(nalloc_slot_try_from_address(
      reciprocal, slab_base, slab_base + slab_bytes, slab_bytes, 64U, &slot));
  EXPECT_FALSE(nalloc_slot_try_from_address(
      reciprocal, slab_base, slab_base + 1U, slab_bytes, 64U, &slot));
  EXPECT_FALSE(nalloc_slot_try_from_address(
      reciprocal, slab_base, slab_base + 32U, slab_bytes, 64U, &slot));
  EXPECT_FALSE(nalloc_slot_try_from_address(reciprocal, slab_base,
                                            slab_base + last_slot_offset,
                                            slab_bytes, 63U, &slot));
  EXPECT_FALSE(nalloc_slot_try_from_address(reciprocal, slab_base, slab_base,
                                            0U, 64U, &slot));
  EXPECT_FALSE(nalloc_slot_try_from_address(
      reciprocal, slab_base, slab_base, NALLOC_RECIPROCAL_MAX_SLAB_BYTES + 1U,
      64U, &slot));
  EXPECT_FALSE(nalloc_slot_try_from_address(reciprocal, slab_base, slab_base,
                                            slab_bytes, 0U, &slot));
  EXPECT_FALSE(nalloc_slot_try_from_address(reciprocal, slab_base, slab_base,
                                            slab_bytes, 64U, nullptr));

  ASSERT_TRUE(nalloc_slot_try_from_address(reciprocal, slab_base,
                                           slab_base + last_slot_offset,
                                           slab_bytes, 64U, &slot));
  EXPECT_EQ(slot, 63U);
}

TEST(ReciprocalModel, SupportsHighUnsignedAddressesWithoutSignedArithmetic) {
  nalloc_reciprocal_u32 reciprocal{};
  ASSERT_TRUE(nalloc_reciprocal_generate(48U, &reciprocal));
  constexpr std::uintptr_t slab_base =
      std::numeric_limits<std::uintptr_t>::max() - 4095U;
  constexpr std::uintptr_t slot_offset = std::uintptr_t{48} * 31U;
  std::uint16_t slot = 0U;

  ASSERT_TRUE(nalloc_slot_try_from_address(
      reciprocal, slab_base, slab_base + slot_offset, 4096U, 32U, &slot));
  EXPECT_EQ(slot, 31U);
  EXPECT_FALSE(nalloc_slot_try_from_address(reciprocal, slab_base,
                                            slab_base - 1U, 4096U, 32U, &slot));
}

} // namespace
