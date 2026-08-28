#include <array>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "experiments/size_classes/size_class_model.h"

namespace {

constexpr std::array<std::uint32_t, 40> baseline{
    16,   32,   48,    64,    80,    96,    112,   128,   160,   192,
    224,  256,  320,   384,   448,   512,   640,   768,   896,   1024,
    1280, 1536, 1792,  2048,  2560,  3072,  3584,  4096,  5120,  6144,
    7168, 8192, 10240, 12288, 14336, 16384, 20480, 24576, 28672, 32768,
};

TEST(SizeClassModel, ReproducesDocumentedFortyClassBaseline) {
  nalloc_size_class_candidate candidate{};
  ASSERT_TRUE(
      nalloc_size_class_generate(NALLOC_SIZE_CLASS_PROFILE_40, &candidate));
  ASSERT_EQ(candidate.count, baseline.size());
  for (std::size_t index = 0; index < baseline.size(); ++index) {
    EXPECT_EQ(candidate.sizes[index], baseline[index]);
  }
}

TEST(SizeClassModel, GeneratesMonotonicAlignedCandidates) {
  constexpr std::array<std::uint8_t, 3> expected_counts{40, 44, 48};
  for (nalloc_size_class_profile profile = NALLOC_SIZE_CLASS_PROFILE_40;
       profile < NALLOC_SIZE_CLASS_PROFILE_COUNT; ++profile) {
    nalloc_size_class_candidate candidate{};
    ASSERT_TRUE(nalloc_size_class_generate(profile, &candidate));
    ASSERT_EQ(candidate.count, expected_counts[profile]);
    EXPECT_EQ(candidate.sizes[0], NALLOC_SIZE_CLASS_QUANTUM);
    EXPECT_EQ(candidate.sizes[candidate.count - 1U],
              NALLOC_SIZE_CLASS_SMALL_LIMIT);
    for (std::uint8_t index = 0; index < candidate.count; ++index) {
      EXPECT_EQ(candidate.sizes[index] % NALLOC_SIZE_CLASS_QUANTUM, 0U);
      if (index != 0U) {
        EXPECT_LT(candidate.sizes[index - 1U], candidate.sizes[index]);
      }
    }
  }
}

TEST(SizeClassModel, MapsEverySmallRequestExactlyInEveryImplementation) {
  std::array<std::uint8_t, NALLOC_SIZE_CLASS_MAP_ENTRIES> full_map{};
  for (nalloc_size_class_profile profile = NALLOC_SIZE_CLASS_PROFILE_40;
       profile < NALLOC_SIZE_CLASS_PROFILE_COUNT; ++profile) {
    nalloc_size_class_candidate candidate{};
    ASSERT_TRUE(nalloc_size_class_generate(profile, &candidate));
    nalloc_size_class_build_full_map(&candidate, full_map.data());
    for (std::size_t size = 1; size <= NALLOC_SIZE_CLASS_SMALL_LIMIT; ++size) {
      const std::uint8_t reference =
          nalloc_size_class_map_reference(&candidate, size);
      EXPECT_EQ(nalloc_size_class_map_compact(&candidate, size), reference)
          << "profile=" << static_cast<unsigned int>(profile)
          << " size=" << size;
      EXPECT_EQ(nalloc_size_class_map_full(full_map.data(), size), reference)
          << "profile=" << static_cast<unsigned int>(profile)
          << " size=" << size;
      if (profile == NALLOC_SIZE_CLASS_PROFILE_40) {
        EXPECT_EQ(nalloc_size_class_map_40_arithmetic(size), reference)
            << "size=" << size;
      }
    }
  }
}

TEST(SizeClassModel, RejectsRequestsOutsideTheSmallRegime) {
  nalloc_size_class_candidate candidate{};
  ASSERT_TRUE(
      nalloc_size_class_generate(NALLOC_SIZE_CLASS_PROFILE_40, &candidate));
  std::array<std::uint8_t, NALLOC_SIZE_CLASS_MAP_ENTRIES> full_map{};
  nalloc_size_class_build_full_map(&candidate, full_map.data());

  EXPECT_EQ(nalloc_size_class_map_reference(&candidate, 0U),
            NALLOC_SIZE_CLASS_INVALID);
  EXPECT_EQ(nalloc_size_class_map_compact(&candidate, 0U),
            NALLOC_SIZE_CLASS_INVALID);
  EXPECT_EQ(nalloc_size_class_map_40_arithmetic(0U), NALLOC_SIZE_CLASS_INVALID);
  EXPECT_EQ(nalloc_size_class_map_full(full_map.data(), 0U),
            NALLOC_SIZE_CLASS_INVALID);
  EXPECT_EQ(nalloc_size_class_map_compact(&candidate,
                                          NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U),
            NALLOC_SIZE_CLASS_INVALID);
}

TEST(SizeClassModel, ShapesRespectPageSlotAndBitmapLimits) {
  for (nalloc_size_class_profile profile = NALLOC_SIZE_CLASS_PROFILE_40;
       profile < NALLOC_SIZE_CLASS_PROFILE_COUNT; ++profile) {
    nalloc_size_class_candidate candidate{};
    ASSERT_TRUE(nalloc_size_class_generate(profile, &candidate));
    for (std::uint8_t index = 0; index < candidate.count; ++index) {
      for (nalloc_shape_layout layout = NALLOC_SHAPE_PACKED;
           layout <= NALLOC_SHAPE_PAGE_CONTAINED; ++layout) {
        nalloc_small_slab_shape shape{};
        ASSERT_TRUE(nalloc_small_slab_shape_search(candidate.sizes[index],
                                                   layout, &shape));
        EXPECT_GE(shape.slab_pages, 1U);
        EXPECT_LE(shape.slab_pages, NALLOC_SHAPE_MAX_PAGES);
        EXPECT_GE(shape.slot_count, 1U);
        EXPECT_LE(shape.slot_count, NALLOC_SHAPE_MAX_SLOTS);
        EXPECT_EQ(shape.bitmap_words, (shape.slot_count + 63U) / 64U);
        const std::uint32_t slab_bytes =
            shape.slab_pages * NALLOC_SHAPE_PAGE_BYTES;
        EXPECT_EQ(shape.tail_bytes,
                  slab_bytes - shape.slot_count * candidate.sizes[index]);
        const unsigned int final_bits = shape.slot_count % 64U;
        const std::uint64_t expected_mask =
            final_bits == 0U ? UINT64_MAX : (UINT64_C(1) << final_bits) - 1U;
        EXPECT_EQ(shape.final_word_mask, expected_mask);
        if (layout == NALLOC_SHAPE_PAGE_CONTAINED) {
          EXPECT_FALSE(shape.has_avoidable_page_crossing);
        }
      }
    }
  }
}

TEST(SizeClassModel, BalancedScoreAvoidsOversizedExactFitSlabs) {
  nalloc_small_slab_shape tiny{};
  nalloc_small_slab_shape largest{};
  ASSERT_TRUE(nalloc_small_slab_shape_search(16U, NALLOC_SHAPE_PACKED, &tiny));
  ASSERT_TRUE(nalloc_small_slab_shape_search(NALLOC_SIZE_CLASS_SMALL_LIMIT,
                                             NALLOC_SHAPE_PACKED, &largest));

  EXPECT_EQ(tiny.slab_pages, 1U);
  EXPECT_EQ(tiny.slot_count, 256U);
  EXPECT_EQ(largest.slab_pages, 8U);
  EXPECT_EQ(largest.slot_count, 1U);
}

} // namespace
