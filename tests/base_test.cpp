#include <cstddef>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "nalloc/internal/base.h"

TEST(Base, ChecksSizeArithmeticAndAlignment) {
  std::size_t result = 0U;
  EXPECT_TRUE(nalloc_size_try_add(7U, 9U, &result));
  EXPECT_EQ(result, 16U);
  EXPECT_FALSE(nalloc_size_try_add(std::numeric_limits<std::size_t>::max(), 1U,
                                   &result));
  EXPECT_FALSE(nalloc_size_try_add(1U, 1U, nullptr));

  EXPECT_TRUE(nalloc_size_try_multiply(7U, 9U, &result));
  EXPECT_EQ(result, 63U);
  EXPECT_FALSE(nalloc_size_try_multiply(std::numeric_limits<std::size_t>::max(),
                                        2U, &result));

  EXPECT_TRUE(nalloc_size_try_align_up(65U, 64U, &result));
  EXPECT_EQ(result, 128U);
  EXPECT_TRUE(nalloc_size_try_align_up(128U, 64U, &result));
  EXPECT_EQ(result, 128U);
  EXPECT_FALSE(nalloc_size_try_align_up(65U, 0U, &result));
  EXPECT_FALSE(nalloc_size_try_align_up(65U, 48U, &result));
  EXPECT_FALSE(nalloc_size_try_align_up(std::numeric_limits<std::size_t>::max(),
                                        64U, &result));
}

TEST(Base, ChecksUnsignedAddressArithmeticBeforeMutation) {
  std::uintptr_t result = 0U;
  EXPECT_TRUE(nalloc_uintptr_try_add(7U, 9U, &result));
  EXPECT_EQ(result, 16U);
  EXPECT_FALSE(nalloc_uintptr_try_add(
      std::numeric_limits<std::uintptr_t>::max(), 1U, &result));
  EXPECT_TRUE(nalloc_uintptr_try_multiply(4096U, 512U, &result));
  EXPECT_EQ(result, 2U * 1024U * 1024U);
  EXPECT_FALSE(nalloc_uintptr_try_multiply(
      std::numeric_limits<std::uintptr_t>::max(), 2U, &result));

  EXPECT_TRUE(nalloc_uintptr_try_align_up(4097U, 4096U, &result));
  EXPECT_EQ(result, 8192U);
  EXPECT_FALSE(nalloc_uintptr_try_align_up(
      std::numeric_limits<std::uintptr_t>::max(), 4096U, &result));
}

TEST(Base, TreatsAddressRangesAsHalfOpen) {
  EXPECT_TRUE(nalloc_uintptr_ranges_overlap(100U, 200U, 150U, 250U));
  EXPECT_TRUE(nalloc_uintptr_ranges_overlap(150U, 250U, 100U, 200U));
  EXPECT_FALSE(nalloc_uintptr_ranges_overlap(100U, 200U, 200U, 300U));
  EXPECT_FALSE(nalloc_uintptr_ranges_overlap(200U, 300U, 100U, 200U));
}

TEST(Base, DerivesOnlyPowerOfTwoPageShifts) {
  unsigned int shift = 0U;
  EXPECT_TRUE(nalloc_page_shift_from_size(4096U, &shift));
  EXPECT_EQ(shift, 12U);
  EXPECT_TRUE(nalloc_page_shift_from_size(65536U, &shift));
  EXPECT_EQ(shift, 16U);
  EXPECT_FALSE(nalloc_page_shift_from_size(0U, &shift));
  EXPECT_FALSE(nalloc_page_shift_from_size(6144U, &shift));
  EXPECT_FALSE(nalloc_page_shift_from_size(4096U, nullptr));
}
