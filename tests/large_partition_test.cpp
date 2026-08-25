#include <array>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/large_partition.h"
#include "nalloc/internal/large_zone.h"
#include "test-support/large_zone_groups.h"

namespace {

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_large_partition_chunk_kind classify_linear(std::uint8_t profile,
                                                  std::uint32_t chunk) {
  const auto &partition = nalloc_large_partition_records[profile];
  if (chunk >= partition.chunk_count) {
    return NALLOC_LARGE_PARTITION_CHUNK_INVALID;
  }
  if (chunk < partition.ordinary_chunk_count) {
    return NALLOC_LARGE_PARTITION_CHUNK_ORDINARY;
  }
  for (std::uint8_t index = 0U; index < NALLOC_LARGE_ZONE_COUNT; ++index) {
    const auto &span = nalloc_large_partition_zone_spans[profile][index];
    const auto &zone = nalloc_large_zone_records[index];
    const std::uint64_t end =
        static_cast<std::uint64_t>(span.first_chunk) +
        static_cast<std::uint64_t>(span.extent_count) * zone.stride_chunks;
    if (chunk >= span.first_chunk && chunk < end) {
      return NALLOC_LARGE_PARTITION_CHUNK_LARGE;
    }
  }
  return NALLOC_LARGE_PARTITION_CHUNK_PADDING;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

TEST(LargePartition, GeneratedProfilesAreCompactCanonicalAndBounded) {
  EXPECT_EQ(sizeof(nalloc_large_partition_records), 24U);
  EXPECT_EQ(sizeof(nalloc_large_partition_zone_spans), 600U);
  EXPECT_EQ(sizeof(nalloc_large_partition_route), 8U);
  EXPECT_EQ(sizeof(nalloc_large_partition_group_config), 8U);

  constexpr std::array<std::uint32_t, 3U> expected_chunks{8388608U, 2097152U,
                                                          524288U};
  for (std::uint8_t profile = 0U;
       profile < NALLOC_LARGE_PARTITION_PROFILE_COUNT; ++profile) {
    const nalloc_large_partition_record *const partition =
        nalloc_large_partition_record_checked(profile);
    ASSERT_NE(partition, nullptr);
    EXPECT_EQ(partition->chunk_count, expected_chunks[profile]);
    EXPECT_EQ(partition->ordinary_chunk_count,
              expected_chunks[profile] * 7U / 8U);
    EXPECT_EQ(partition->ordinary_chunk_count % 256U, 0U);
    EXPECT_TRUE(nalloc_large_partition_is_canonical(
        profile, partition, nalloc_large_partition_zone_spans[profile]));

    std::uint64_t previous_end = partition->ordinary_chunk_count;
    for (std::uint8_t index = 0U; index < NALLOC_LARGE_ZONE_COUNT; ++index) {
      const auto zone = nalloc_large_zone_id_make(index);
      const nalloc_large_partition_zone_span *const span =
          nalloc_large_partition_zone_span_checked(profile, zone);
      ASSERT_NE(span, nullptr);
      EXPECT_GE(span->first_chunk, previous_end);
      EXPECT_EQ(span->first_chunk %
                    nalloc_large_zone_records[index].stride_chunks,
                0U);
      previous_end = static_cast<std::uint64_t>(span->first_chunk) +
                     static_cast<std::uint64_t>(span->extent_count) *
                         nalloc_large_zone_records[index].stride_chunks;
      EXPECT_LE(previous_end, partition->chunk_count);
    }
  }
}

TEST(LargePartition, RoutesZoneBoundariesAndEveryConfiguredGroup) {
  for (std::uint8_t profile = 0U;
       profile < NALLOC_LARGE_PARTITION_PROFILE_COUNT; ++profile) {
    for (std::uint8_t index = 0U; index < NALLOC_LARGE_ZONE_COUNT; ++index) {
      const auto zone = nalloc_large_zone_id_make(index);
      const auto &span = nalloc_large_partition_zone_spans[profile][index];
      const auto &zone_record = nalloc_large_zone_records[index];
      nalloc_large_partition_route route{};
      EXPECT_EQ(nalloc_large_partition_classify_checked(
                    profile, nalloc_chunk_id_make(span.first_chunk), &route),
                NALLOC_LARGE_PARTITION_CHUNK_LARGE);
      EXPECT_EQ(route.zone.value, index);
      EXPECT_EQ(route.group.value, 0U);
      EXPECT_EQ(route.extent.value, 0U);
      EXPECT_EQ(route.chunk_offset, 0U);

      const std::uint32_t last_chunk =
          span.first_chunk + span.extent_count * zone_record.stride_chunks - 1U;
      EXPECT_EQ(nalloc_large_partition_classify_checked(
                    profile, nalloc_chunk_id_make(last_chunk), &route),
                NALLOC_LARGE_PARTITION_CHUNK_LARGE);
      EXPECT_EQ(route.zone.value, index);
      EXPECT_EQ(route.group.value, (span.extent_count - 1U) / 256U);
      EXPECT_EQ(route.extent.value, (span.extent_count - 1U) % 256U);
      EXPECT_EQ(route.chunk_offset, zone_record.stride_chunks - 1U);

      std::uint16_t group_count = 0U;
      ASSERT_TRUE(nalloc_large_partition_group_count_checked(profile, zone,
                                                             &group_count));
      ASSERT_GT(group_count, 0U);
      std::uint32_t covered = 0U;
      for (std::uint16_t group = 0U; group < group_count; ++group) {
        nalloc_large_partition_group_config config{};
        ASSERT_TRUE(nalloc_large_partition_group_config_checked(
            profile, zone, nalloc_large_group_id_make(group), &config));
        EXPECT_EQ(config.zone.value, index);
        EXPECT_EQ(config.reserved, 0U);
        EXPECT_EQ(config.first_chunk.value,
                  span.first_chunk + covered * zone_record.stride_chunks);
        EXPECT_GT(config.extent_count, 0U);
        EXPECT_LE(config.extent_count, 256U);
        ASSERT_TRUE(nalloc_test_large_zone_group_reset(
            0U, config.zone, config.first_chunk, config.extent_count));
        ASSERT_EQ(nalloc_large_partition_classify_checked(
                      profile, config.first_chunk, &route),
                  NALLOC_LARGE_PARTITION_CHUNK_LARGE);
        EXPECT_EQ(route.group.value, group);
        EXPECT_EQ(route.extent.value, 0U);
        EXPECT_EQ(route.chunk_offset, 0U);
        covered += config.extent_count;
      }
      EXPECT_EQ(covered, span.extent_count);
      nalloc_large_partition_group_config invalid{};
      EXPECT_FALSE(nalloc_large_partition_group_config_checked(
          profile, zone, nalloc_large_group_id_make(group_count), &invalid));
    }
  }
}

TEST(LargePartition, BinaryClassificationMatchesIndependentLinearModel) {
  std::uint32_t state = 0x9e3779b9U;
  for (std::uint8_t profile = 0U;
       profile < NALLOC_LARGE_PARTITION_PROFILE_COUNT; ++profile) {
    const auto &partition = nalloc_large_partition_records[profile];
    for (std::uint32_t sample = 0U; sample < 50000U; ++sample) {
      state = state * 1664525U + 1013904223U;
      const std::uint32_t chunk = state % partition.chunk_count;
      nalloc_large_partition_route route{};
      EXPECT_EQ(nalloc_large_partition_classify_checked(
                    profile, nalloc_chunk_id_make(chunk), &route),
                classify_linear(profile, chunk));
    }
  }
}

TEST(LargePartition, RejectsInvalidAndCorruptedInputs) {
  nalloc_large_partition_route route{};
  EXPECT_EQ(nalloc_large_partition_classify_checked(
                NALLOC_LARGE_PARTITION_PROFILE_COUNT, nalloc_chunk_id_make(0U),
                &route),
            NALLOC_LARGE_PARTITION_CHUNK_INVALID);
  EXPECT_EQ(nalloc_large_partition_classify_checked(
                0U, nalloc_chunk_id_invalid(), &route),
            NALLOC_LARGE_PARTITION_CHUNK_INVALID);
  EXPECT_EQ(
      nalloc_large_partition_classify_checked(
          0U,
          nalloc_chunk_id_make(nalloc_large_partition_records[0].chunk_count),
          &route),
      NALLOC_LARGE_PARTITION_CHUNK_INVALID);
  EXPECT_EQ(nalloc_large_partition_classify_checked(
                0U, nalloc_chunk_id_make(0U), nullptr),
            NALLOC_LARGE_PARTITION_CHUNK_INVALID);
  EXPECT_FALSE(nalloc_large_partition_chunk_is_ordinary_checked(
      0U, nalloc_chunk_id_make(
              nalloc_large_partition_records[0].ordinary_chunk_count)));

  nalloc_large_partition_record corrupt = nalloc_large_partition_records[0];
  ++corrupt.ordinary_chunk_count;
  EXPECT_FALSE(nalloc_large_partition_is_canonical(
      0U, &corrupt, nalloc_large_partition_zone_spans[0]));
  std::array<nalloc_large_partition_zone_span, NALLOC_LARGE_ZONE_COUNT> spans{};
  for (std::size_t index = 0U; index < spans.size(); ++index) {
    spans[index] = nalloc_large_partition_zone_spans[0][index];
  }
  ++spans[7U].first_chunk;
  EXPECT_FALSE(nalloc_large_partition_is_canonical(
      0U, &nalloc_large_partition_records[0], spans.data()));
}

} // namespace
