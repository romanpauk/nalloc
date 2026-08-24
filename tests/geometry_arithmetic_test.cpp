#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "experiments/geometry/geometry_arithmetic.h"

namespace {

constexpr std::uintptr_t kibibytes(std::uintptr_t value) {
  return value << 10U;
}

constexpr std::uintptr_t gibibytes(std::uintptr_t value) {
  return value << 30U;
}

TEST(GeometryArithmetic, MapsPayloadPagesToDenseDescriptors) {
  const nalloc_geometry_model geometry{gibibytes(16), gibibytes(32),
                                       gibibytes(4), 12};

  std::uintptr_t descriptor = 0;
  EXPECT_TRUE(nalloc_geometry_descriptor_checked(&geometry, geometry.user_base,
                                                 &descriptor));
  EXPECT_EQ(descriptor, geometry.metadata_base);

  const std::uintptr_t page = geometry.user_base + kibibytes(4) + 73U;
  EXPECT_TRUE(nalloc_geometry_descriptor_checked(&geometry, page, &descriptor));
  EXPECT_EQ(descriptor,
            geometry.metadata_base + NALLOC_GEOMETRY_DESCRIPTOR_BYTES);
}

TEST(GeometryArithmetic, RejectsAddressesOutsideTheWindowBeforeSubtracting) {
  const nalloc_geometry_model geometry{gibibytes(16), gibibytes(32),
                                       gibibytes(4), 12};
  std::uintptr_t descriptor = 0;

  EXPECT_FALSE(nalloc_geometry_descriptor_checked(
      &geometry, geometry.user_base - 1U, &descriptor));
  EXPECT_FALSE(nalloc_geometry_descriptor_checked(
      &geometry, geometry.user_base + geometry.window_bytes, &descriptor));
}

TEST(GeometryArithmetic, RejectsMetadataAddressOverflow) {
  const nalloc_geometry_model geometry{
      gibibytes(16), std::numeric_limits<std::uintptr_t>::max() - 3U,
      gibibytes(4), 12};
  std::uintptr_t descriptor = 0;

  EXPECT_FALSE(nalloc_geometry_descriptor_checked(
      &geometry, geometry.user_base + kibibytes(4), &descriptor));
}

TEST(GeometryArithmetic, RejectsInvalidShiftBeforeShifting) {
  const nalloc_geometry_model geometry{
      gibibytes(16), gibibytes(32), gibibytes(4), sizeof(std::uintptr_t) * 8U};
  std::uintptr_t descriptor = 0;

  EXPECT_FALSE(nalloc_geometry_descriptor_checked(&geometry, geometry.user_base,
                                                  &descriptor));
}

TEST(GeometryArithmetic, ConvertsPageIdsWithoutSignedArithmetic) {
  const nalloc_geometry_model geometry{gibibytes(16), gibibytes(32),
                                       gibibytes(4), 12};
  std::uintptr_t address = 0;

  EXPECT_TRUE(nalloc_geometry_page_address_checked(&geometry, 7U, &address));
  EXPECT_EQ(address, geometry.user_base + 7U * kibibytes(4));
  EXPECT_FALSE(nalloc_geometry_page_address_checked(
      &geometry, std::numeric_limits<std::uint32_t>::max(), &address));
}

TEST(GeometryArithmetic, SplitsPageIdsAtChunkBoundaries) {
  EXPECT_EQ(nalloc_geometry_chunk_id(511U), 0U);
  EXPECT_EQ(nalloc_geometry_page_in_chunk(511U), 511U);
  EXPECT_EQ(nalloc_geometry_chunk_id(512U), 1U);
  EXPECT_EQ(nalloc_geometry_page_in_chunk(512U), 0U);
}

} // namespace
