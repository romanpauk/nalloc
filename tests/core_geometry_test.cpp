#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "nalloc/internal/geometry.h"

namespace {

constexpr std::uintptr_t kibibytes(std::uintptr_t value) {
  return value << 10U;
}

constexpr std::uintptr_t mebibytes(std::uintptr_t value) {
  return value << 20U;
}

constexpr std::uintptr_t tebibytes(std::uintptr_t value) {
  return value << 40U;
}

constexpr std::uintptr_t kUserBase = tebibytes(1U);
constexpr std::uintptr_t kDescriptorBase = tebibytes(32U);

nalloc_geometry make_geometry(nalloc_geometry_profile profile,
                              std::size_t page_size) {
  nalloc_geometry geometry{};
  const nalloc_geometry_config config{
      profile,
      page_size,
      kUserBase,
      kDescriptorBase,
  };
  EXPECT_TRUE(nalloc_geometry_configure(config, &geometry));
  return geometry;
}

TEST(ShadowMapper, MapsEveryGranuleWithArithmetic) {
  constexpr std::uintptr_t payload_base = tebibytes(1U);
  constexpr std::size_t payload_bytes = mebibytes(4U);
  constexpr std::uintptr_t shadow_base = tebibytes(2U);
  nalloc_shadow_mapper mapper{};
  const nalloc_shadow_config config{
      payload_base, payload_bytes, shadow_base, 8U, 12U,
  };
  ASSERT_TRUE(nalloc_shadow_configure(config, &mapper));
  EXPECT_EQ(mapper.entry_count, 1024U);
  EXPECT_EQ(mapper.shadow_bytes, 8192U);

  for (std::uintptr_t index = 0U; index < mapper.entry_count; ++index) {
    const std::uintptr_t address = payload_base + index * kibibytes(4U);
    const std::uintptr_t expected = shadow_base + index * 8U;
    std::uintptr_t shadow = 0U;
    std::uintptr_t recovered_index = 0U;
    ASSERT_TRUE(nalloc_shadow_for_address_checked(&mapper, address, &shadow));
    EXPECT_EQ(shadow, expected);
    EXPECT_EQ(nalloc_shadow_for_address_unchecked(&mapper, address + 4095U),
              expected);
    EXPECT_TRUE(nalloc_shadow_for_index_checked(&mapper, index, &shadow));
    EXPECT_EQ(shadow, expected);
    EXPECT_TRUE(nalloc_shadow_index_for_address_checked(
        &mapper, address + 4095U, &recovered_index));
    EXPECT_EQ(recovered_index, index);
  }
}

TEST(ShadowMapper, RejectsBoundsOverflowAlignmentAndOverlap) {
  constexpr std::uintptr_t payload_base = tebibytes(1U);
  constexpr std::uintptr_t shadow_base = tebibytes(2U);
  nalloc_shadow_mapper mapper{};
  nalloc_shadow_config config{
      payload_base, mebibytes(4U), shadow_base, 8U, 12U,
  };
  ASSERT_TRUE(nalloc_shadow_configure(config, &mapper));
  std::uintptr_t result = 0U;
  EXPECT_FALSE(
      nalloc_shadow_for_address_checked(&mapper, payload_base - 1U, &result));
  EXPECT_FALSE(nalloc_shadow_for_address_checked(
      &mapper, payload_base + mapper.payload_bytes, &result));
  EXPECT_FALSE(
      nalloc_shadow_for_index_checked(&mapper, mapper.entry_count, &result));

  config.payload_base += 1U;
  EXPECT_FALSE(nalloc_shadow_configure(config, &mapper));
  config.payload_base = payload_base;
  config.payload_bytes += 1U;
  EXPECT_FALSE(nalloc_shadow_configure(config, &mapper));
  config.payload_bytes = mebibytes(4U);
  config.entry_bytes = 0U;
  EXPECT_FALSE(nalloc_shadow_configure(config, &mapper));
  config.entry_bytes = 8U;
  config.granule_shift = sizeof(std::uintptr_t) * 8U;
  EXPECT_FALSE(nalloc_shadow_configure(config, &mapper));
  config.granule_shift = 12U;
  config.shadow_base = payload_base + kibibytes(4U);
  EXPECT_FALSE(nalloc_shadow_configure(config, &mapper));
  EXPECT_FALSE(nalloc_shadow_configure(config, nullptr));
}

TEST(CoreGeometry, ConfiguresEveryProfileAndNativePageCandidate) {
  constexpr std::array<nalloc_geometry_profile, 3> profiles{
      NALLOC_GEOMETRY_G16,
      NALLOC_GEOMETRY_G4,
      NALLOC_GEOMETRY_G1,
  };
  constexpr std::array<std::size_t, 3> page_sizes{
      kibibytes(4U),
      kibibytes(16U),
      kibibytes(64U),
  };

  for (const nalloc_geometry_profile profile : profiles) {
    std::uint64_t target_bytes = 0U;
    ASSERT_TRUE(nalloc_geometry_profile_target_bytes(profile, &target_bytes));
    for (const std::size_t page_size : page_sizes) {
      const nalloc_geometry geometry = make_geometry(profile, page_size);
      const std::uint64_t expected_pages_wide = target_bytes / page_size;
      const std::uint32_t expected_pages =
          expected_pages_wide > NALLOC_MAX_PAGE_COUNT
              ? NALLOC_MAX_PAGE_COUNT
              : static_cast<std::uint32_t>(expected_pages_wide);
      EXPECT_EQ(geometry.page_count, expected_pages);
      EXPECT_EQ(geometry.window_bytes,
                static_cast<std::uintptr_t>(expected_pages) * page_size);
      EXPECT_EQ(geometry.descriptor_bytes,
                static_cast<std::uintptr_t>(expected_pages) *
                    NALLOC_DESCRIPTOR_BYTES);
      EXPECT_EQ(geometry.descriptors.entry_count, expected_pages);
      EXPECT_EQ(geometry.chunk_count,
                expected_pages / NALLOC_CHUNK_PAGES +
                    (expected_pages % NALLOC_CHUNK_PAGES != 0U ? 1U : 0U));
    }
  }
}

TEST(CoreGeometry, ReservesAllOnesAsInvalidInTheLargestProfile) {
  const nalloc_geometry geometry =
      make_geometry(NALLOC_GEOMETRY_G16, kibibytes(4U));
  EXPECT_EQ(geometry.page_count, std::numeric_limits<std::uint32_t>::max());
  EXPECT_EQ(geometry.window_bytes,
            (tebibytes(16U) - static_cast<std::uintptr_t>(kibibytes(4U))));
  EXPECT_FALSE(nalloc_page_id_is_valid(nalloc_page_id_invalid()));

  const nalloc_page_id last = nalloc_page_id_make(geometry.page_count - 1U);
  std::uintptr_t address = 0U;
  std::uintptr_t descriptor = 0U;
  ASSERT_TRUE(nalloc_geometry_page_address_checked(&geometry, last, &address));
  EXPECT_EQ(address + kibibytes(4U),
            geometry.user_base + geometry.window_bytes);
  ASSERT_TRUE(nalloc_geometry_descriptor_checked(&geometry, last, &descriptor));
  EXPECT_EQ(descriptor + NALLOC_DESCRIPTOR_BYTES,
            geometry.descriptor_base + geometry.descriptor_bytes);
  EXPECT_FALSE(nalloc_geometry_page_address_checked(
      &geometry, nalloc_page_id_invalid(), &address));
}

TEST(CoreGeometry, ConvertsAddressPageDescriptorAndChunkBoundaries) {
  const nalloc_geometry geometry =
      make_geometry(NALLOC_GEOMETRY_G4, kibibytes(4U));
  constexpr std::array<std::uint32_t, 7> page_values{
      0U, 1U, 511U, 512U, 513U, 65535U, (1U << 30U) - 1U,
  };

  for (const std::uint32_t value : page_values) {
    const nalloc_page_id page_id = nalloc_page_id_make(value);
    std::uintptr_t address = 0U;
    std::uintptr_t descriptor = 0U;
    nalloc_page_id recovered = nalloc_page_id_invalid();
    ASSERT_TRUE(
        nalloc_geometry_page_address_checked(&geometry, page_id, &address));
    EXPECT_TRUE(nalloc_geometry_page_id_checked(
        &geometry, address + kibibytes(4U) - 1U, &recovered));
    EXPECT_TRUE(nalloc_page_id_equal(recovered, page_id));
    EXPECT_TRUE(nalloc_geometry_descriptor_for_address_checked(
        &geometry, address + 31U, &descriptor));
    EXPECT_EQ(descriptor,
              geometry.descriptor_base +
                  static_cast<std::uintptr_t>(value) * NALLOC_DESCRIPTOR_BYTES);
    const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(page_id);
    EXPECT_EQ(chunk.value, value / NALLOC_CHUNK_PAGES);
    EXPECT_EQ(nalloc_geometry_page_in_chunk_unchecked(page_id).value,
              value % NALLOC_CHUNK_PAGES);
  }

  nalloc_page_id page_id = nalloc_page_id_invalid();
  EXPECT_FALSE(nalloc_geometry_page_id_checked(
      &geometry, geometry.user_base - 1U, &page_id));
  EXPECT_FALSE(nalloc_geometry_page_id_checked(
      &geometry, geometry.user_base + geometry.window_bytes, &page_id));
}

TEST(CoreGeometry, FindsChunkStartsIncludingTheFinalPartialChunk) {
  const nalloc_geometry geometry =
      make_geometry(NALLOC_GEOMETRY_G16, kibibytes(4U));
  const nalloc_chunk_id last_chunk =
      nalloc_chunk_id_make(geometry.chunk_count - 1U);
  nalloc_page_id first_page = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_geometry_chunk_first_page_checked(&geometry, last_chunk,
                                                       &first_page));
  EXPECT_EQ(first_page.value, last_chunk.value * NALLOC_CHUNK_PAGES);
  EXPECT_LT(first_page.value, geometry.page_count);
  EXPECT_FALSE(nalloc_geometry_chunk_first_page_checked(
      &geometry, nalloc_chunk_id_make(geometry.chunk_count), &first_page));
}

TEST(CoreGeometry, ReconstructsChunkLocalPageIdsIncludingFinalChunkBounds) {
  const nalloc_geometry geometry =
      make_geometry(NALLOC_GEOMETRY_G16, kibibytes(4U));
  constexpr std::array<std::uint32_t, 4> references{0U, 511U, 512U, 700U};
  constexpr std::array<std::uint16_t, 3> local_pages{0U, 255U, 511U};
  for (const std::uint32_t reference_value : references) {
    for (const std::uint16_t local_value : local_pages) {
      nalloc_page_id page_id = nalloc_page_id_invalid();
      ASSERT_TRUE(nalloc_geometry_page_id_in_same_chunk_checked(
          &geometry, nalloc_page_id_make(reference_value),
          nalloc_chunk_page_id_make(local_value), &page_id));
      EXPECT_EQ(page_id.value,
                (reference_value & ~(NALLOC_CHUNK_PAGES - 1U)) | local_value);
    }
  }

  const nalloc_page_id final_reference =
      nalloc_page_id_make(geometry.page_count - 1U);
  nalloc_page_id page_id = nalloc_page_id_invalid();
  EXPECT_TRUE(nalloc_geometry_page_id_in_same_chunk_checked(
      &geometry, final_reference, nalloc_chunk_page_id_make(510U), &page_id));
  EXPECT_FALSE(nalloc_geometry_page_id_in_same_chunk_checked(
      &geometry, final_reference, nalloc_chunk_page_id_make(511U), &page_id));
  EXPECT_FALSE(nalloc_geometry_page_id_in_same_chunk_checked(
      &geometry, final_reference, nalloc_chunk_page_id_make(512U), &page_id));
  EXPECT_FALSE(nalloc_geometry_page_id_in_same_chunk_checked(
      &geometry, nalloc_page_id_invalid(), nalloc_chunk_page_id_make(0U),
      &page_id));
}

TEST(CoreGeometry, RejectsInvalidOrOverlappingConfiguration) {
  nalloc_geometry geometry{};
  nalloc_geometry_config config{
      NALLOC_GEOMETRY_G4,
      kibibytes(4U),
      kUserBase,
      kDescriptorBase,
  };
  EXPECT_TRUE(nalloc_geometry_configure(config, &geometry));
  config.profile = UINT8_MAX;
  EXPECT_FALSE(nalloc_geometry_configure(config, &geometry));
  config.profile = NALLOC_GEOMETRY_G4;
  config.page_size = 6144U;
  EXPECT_FALSE(nalloc_geometry_configure(config, &geometry));
  config.page_size = kibibytes(4U);
  config.user_base += 1U;
  EXPECT_FALSE(nalloc_geometry_configure(config, &geometry));
  config.user_base = kUserBase;
  config.descriptor_base = kUserBase + kibibytes(4U);
  EXPECT_FALSE(nalloc_geometry_configure(config, &geometry));
  config.descriptor_base =
      std::numeric_limits<std::uintptr_t>::max() - kibibytes(4U) + 1U;
  EXPECT_FALSE(nalloc_geometry_configure(config, &geometry));
  EXPECT_FALSE(nalloc_geometry_configure(config, nullptr));
}

TEST(CoreGeometry, NamesProfilesWithoutImplicitFallback) {
  EXPECT_STREQ(nalloc_geometry_profile_name(NALLOC_GEOMETRY_G16), "g16");
  EXPECT_STREQ(nalloc_geometry_profile_name(NALLOC_GEOMETRY_G4), "g4");
  EXPECT_STREQ(nalloc_geometry_profile_name(NALLOC_GEOMETRY_G1), "g1");
  EXPECT_STREQ(nalloc_geometry_profile_name(UINT8_MAX), "invalid");
  std::uint64_t target = 0U;
  EXPECT_FALSE(nalloc_geometry_profile_target_bytes(UINT8_MAX, &target));
  EXPECT_FALSE(
      nalloc_geometry_profile_target_bytes(NALLOC_GEOMETRY_G1, nullptr));
}

} // namespace
