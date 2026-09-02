#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "nalloc/internal/size_class.h"

namespace {

constexpr std::array<std::uint32_t, NALLOC_SIZE_CLASS_COUNT> class_sizes{
    16,   32,   48,    64,    80,    96,    112,   128,   160,   192,
    224,  256,  320,   384,   448,   512,   640,   768,   896,   1024,
    1280, 1536, 1792,  2048,  2560,  3072,  3584,  4096,  5120,  6144,
    7168, 8192, 10240, 12288, 14336, 16384, 20480, 24576, 28672, 32768,
};

constexpr std::array<std::uint8_t, NALLOC_SIZE_CLASS_COUNT> slab_pages{
    1,  2,  3,  4,  5,  6,  7,  8,  10, 12, 14, 16,  20, 24,
    28, 32, 30, 30, 28, 32, 30, 30, 28, 32, 30, 30,  28, 32,
    30, 30, 28, 32, 30, 30, 28, 32, 30, 30, 28, 128,
};

constexpr std::array<std::uint16_t, NALLOC_SIZE_CLASS_COUNT> slot_counts{
    256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256,
    256, 256, 192, 160, 128, 128, 96,  80,  64,  64,  48,  40,  32,  32,
    24,  20,  16,  16,  12,  10,  8,   8,   6,   5,   4,   16,
};

TEST(SizeClass, FreezesCompactGeneratedRecords) {
  EXPECT_EQ(sizeof(nalloc_size_class_record), 16U);
  EXPECT_EQ(sizeof(nalloc_size_class_records), 640U);
  EXPECT_EQ(sizeof(nalloc_size_class_map_128), 256U);
  for (std::size_t index = 0U; index < class_sizes.size(); ++index) {
    const nalloc_size_class_record *record = nalloc_size_class_record_for(
        nalloc_class_id_make(static_cast<std::uint8_t>(index)));
    ASSERT_TRUE(nalloc_size_class_record_is_canonical(record));
    EXPECT_EQ(nalloc_size_class_size(record), class_sizes[index]);
    EXPECT_EQ(class_sizes[index] % NALLOC_SIZE_CLASS_MIN_ALIGNMENT, 0U);
    EXPECT_EQ(nalloc_size_class_shape_id(
                  nalloc_class_id_make(static_cast<std::uint8_t>(index))),
              index);
    EXPECT_EQ(record->slab_pages, slab_pages[index]);
    EXPECT_EQ(nalloc_size_class_slot_count(record), slot_counts[index]);
    EXPECT_EQ(nalloc_size_class_bitmap_words(record),
              nalloc_bitmap_word_count(slot_counts[index]));
    EXPECT_EQ(record->final_word_mask,
              nalloc_bitmap_valid_word(
                  slot_counts[index],
                  static_cast<std::uint8_t>(
                      nalloc_size_class_bitmap_words(record) - 1U)));
    EXPECT_EQ(nalloc_size_class_slab_bytes(record),
              class_sizes[index] * slot_counts[index]);
  }
}

TEST(SizeClass, CompactMapMatchesEveryRepresentedBucket) {
  for (std::size_t index = 0U; index < NALLOC_SIZE_CLASS_MAP_COUNT; ++index) {
    const std::size_t request = (index + 1U)
                                << NALLOC_SIZE_CLASS_MAP_GRANULARITY_SHIFT;
    const auto expected = static_cast<std::uint8_t>(
        std::lower_bound(class_sizes.begin(), class_sizes.end(), request) -
        class_sizes.begin());
    EXPECT_EQ(nalloc_size_class_map_128[index], expected) << "index=" << index;
  }
}

TEST(SizeClass, MapsEverySmallSizeAgainstIndependentBoundaries) {
  EXPECT_EQ(nalloc_size_class_map_or_sentinel(0U).value, 0U);
  for (std::size_t size = 1U; size <= NALLOC_SIZE_CLASS_SMALL_LIMIT; ++size) {
    const auto expected = static_cast<std::uint8_t>(
        std::lower_bound(class_sizes.begin(), class_sizes.end(), size) -
        class_sizes.begin());
    EXPECT_EQ(nalloc_size_class_map_small(size).value, expected);
    EXPECT_EQ(nalloc_size_class_map_or_sentinel(size).value, expected);
    EXPECT_EQ(nalloc_size_class_map(size).value, expected);
  }
  EXPECT_EQ(
      nalloc_size_class_map_or_sentinel(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U)
          .value,
      NALLOC_SIZE_CLASS_SENTINEL);
  EXPECT_EQ(
      nalloc_size_class_map_or_sentinel(std::numeric_limits<std::size_t>::max())
          .value,
      NALLOC_SIZE_CLASS_SENTINEL);
  EXPECT_FALSE(nalloc_class_id_is_valid(nalloc_size_class_map(0U)));
  EXPECT_FALSE(nalloc_class_id_is_valid(
      nalloc_size_class_map(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U)));
  EXPECT_FALSE(nalloc_class_id_is_valid(
      nalloc_size_class_map(std::numeric_limits<std::size_t>::max())));
}

TEST(SizeClass, DerivesExactBoundedSlotQuotients) {
  for (std::uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    const nalloc_size_class_record *record =
        nalloc_size_class_record_for(nalloc_class_id_make(index));
    const std::uint32_t class_size = nalloc_size_class_size(record);
    const std::uint32_t slab_bytes = nalloc_size_class_slab_bytes(record);
    for (std::uint32_t offset = 0U; offset < slab_bytes; ++offset) {
      EXPECT_EQ(nalloc_size_class_slot_from_offset(record, offset),
                offset / class_size)
          << "class=" << static_cast<unsigned int>(index)
          << " offset=" << offset;
    }
  }
}

TEST(SizeClass, TrySlotMappingAcceptsOnlyExactObjectStarts) {
  constexpr std::uintptr_t slab_base = std::uintptr_t{0x10000000};
  for (std::uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    const nalloc_class_id size_class = nalloc_class_id_make(index);
    const nalloc_size_class_record *record =
        nalloc_size_class_record_for(size_class);
    const std::uint32_t class_size = nalloc_size_class_size(record);
    for (std::uint16_t expected = 0U;
         expected < nalloc_size_class_slot_count(record); ++expected) {
      const std::uintptr_t address =
          slab_base + static_cast<std::uintptr_t>(expected) * class_size;
      nalloc_slot_id slot = nalloc_slot_id_invalid();
      ASSERT_TRUE(
          nalloc_size_class_try_slot(size_class, slab_base, address, &slot));
      EXPECT_EQ(slot.value, expected);
      if (class_size > 1U) {
        EXPECT_FALSE(nalloc_size_class_try_slot(size_class, slab_base,
                                                address + 1U, &slot));
      }
    }
  }

  nalloc_slot_id slot = nalloc_slot_id_invalid();
  EXPECT_FALSE(nalloc_size_class_try_slot(nalloc_class_id_make(0U), slab_base,
                                          slab_base - 1U, &slot));
  EXPECT_FALSE(nalloc_size_class_try_slot(
      nalloc_class_id_make(0U), slab_base,
      slab_base + NALLOC_SIZE_CLASS_PAGE_BYTES, &slot));
  EXPECT_FALSE(
      nalloc_size_class_try_slot(nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT),
                                 slab_base, slab_base, &slot));
  EXPECT_FALSE(nalloc_size_class_try_slot(nalloc_class_id_make(0U), slab_base,
                                          slab_base, nullptr));
}

TEST(SizeClass, ColdValidationRejectsCorruptRecordsAndIds) {
  EXPECT_EQ(nalloc_size_class_try_record(nalloc_class_id_make(0U)),
            &nalloc_size_class_records[0]);
  EXPECT_EQ(nalloc_size_class_try_record(
                nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT)),
            nullptr);
  EXPECT_EQ(nalloc_size_class_try_record(nalloc_class_id_invalid()), nullptr);
  EXPECT_FALSE(nalloc_size_class_record_is_canonical(nullptr));

  nalloc_size_class_record corrupt = nalloc_size_class_records[12];
  corrupt.reciprocal += 1U;
  EXPECT_FALSE(nalloc_size_class_record_is_canonical(&corrupt));
  corrupt = nalloc_size_class_records[12];
  corrupt.final_word_mask = 0U;
  EXPECT_FALSE(nalloc_size_class_record_is_canonical(&corrupt));
  corrupt = nalloc_size_class_records[12];
  corrupt.size_units = 0U;
  EXPECT_FALSE(nalloc_size_class_record_is_canonical(&corrupt));
  corrupt = nalloc_size_class_records[12];
  corrupt.slab_pages = 0U;
  EXPECT_FALSE(nalloc_size_class_record_is_canonical(&corrupt));
  corrupt = nalloc_size_class_records[39];
  corrupt.slab_pages = 1U;
  EXPECT_FALSE(nalloc_size_class_record_is_canonical(&corrupt));
}

TEST(SizeClass, SizeLogarithmCoversNativeWidthBoundaries) {
  EXPECT_EQ(nalloc_size_floor_log2(1U), 0U);
  EXPECT_EQ(nalloc_size_floor_log2(2U), 1U);
  EXPECT_EQ(nalloc_size_floor_log2(3U), 1U);
  EXPECT_EQ(nalloc_size_floor_log2(32768U), 15U);
  EXPECT_EQ(nalloc_size_floor_log2(std::numeric_limits<std::size_t>::max()),
            sizeof(std::size_t) * 8U - 1U);
}

} // namespace
