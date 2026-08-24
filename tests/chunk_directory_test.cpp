#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <gtest/gtest.h>

#include "nalloc/internal/chunk_directory.h"
#include "nalloc/internal/hierarchical_bitmap.h"

namespace {

TEST(HierarchicalBitmap, FindsSetsAndClearsAcrossEveryWord) {
  constexpr std::array<std::uint16_t, 6> bit_counts{1U,  63U,  64U,
                                                    65U, 255U, 256U};
  for (const std::uint16_t bit_count : bit_counts) {
    nalloc_hierarchical_bitmap bitmap{};
    ASSERT_TRUE(nalloc_hierarchical_bitmap_initialize(&bitmap, bit_count));
    ASSERT_TRUE(nalloc_hierarchical_bitmap_is_canonical(&bitmap));
    std::array<bool, NALLOC_HIERARCHICAL_BITMAP_CAPACITY> model{};

    for (std::uint16_t bit = 0U; bit < bit_count; ++bit) {
      if ((bit % 7U) == 0U || bit + 1U == bit_count) {
        EXPECT_TRUE(nalloc_hierarchical_bitmap_set(&bitmap, bit));
        EXPECT_FALSE(nalloc_hierarchical_bitmap_set(&bitmap, bit));
        model[bit] = true;
      }
    }
    for (std::uint16_t start = 0U; start < bit_count; ++start) {
      const auto iterator =
          std::find(model.begin() + start, model.begin() + bit_count, true);
      std::uint16_t found = UINT16_MAX;
      const bool expected = iterator != model.begin() + bit_count;
      EXPECT_EQ(
          nalloc_hierarchical_bitmap_find_at_or_after(&bitmap, start, &found),
          expected);
      if (expected) {
        EXPECT_EQ(found, static_cast<std::uint16_t>(iterator - model.begin()));
      }
    }
    for (std::uint16_t bit = 0U; bit < bit_count; ++bit) {
      if (model[bit]) {
        EXPECT_TRUE(nalloc_hierarchical_bitmap_clear(&bitmap, bit));
        EXPECT_FALSE(nalloc_hierarchical_bitmap_clear(&bitmap, bit));
      }
    }
    EXPECT_EQ(bitmap.nonempty_word_mask, 0U);
    EXPECT_TRUE(nalloc_hierarchical_bitmap_is_canonical(&bitmap));
  }
}

TEST(HierarchicalBitmap, RejectsInvalidInputsAndSummaryCorruption) {
  nalloc_hierarchical_bitmap bitmap{};
  EXPECT_FALSE(nalloc_hierarchical_bitmap_initialize(nullptr, 1U));
  EXPECT_FALSE(nalloc_hierarchical_bitmap_initialize(&bitmap, 0U));
  EXPECT_FALSE(nalloc_hierarchical_bitmap_initialize(
      &bitmap,
      static_cast<std::uint16_t>(NALLOC_HIERARCHICAL_BITMAP_CAPACITY + 1U)));
  ASSERT_TRUE(nalloc_hierarchical_bitmap_initialize(&bitmap, 65U));
  EXPECT_FALSE(nalloc_hierarchical_bitmap_set(&bitmap, 65U));
  EXPECT_FALSE(nalloc_hierarchical_bitmap_clear(&bitmap, 65U));
  EXPECT_FALSE(
      nalloc_hierarchical_bitmap_find_at_or_after(&bitmap, 65U, nullptr));
  bitmap.words[1] = UINT64_C(2);
  EXPECT_FALSE(nalloc_hierarchical_bitmap_is_canonical(&bitmap));
  bitmap.words[1] = UINT64_C(1);
  bitmap.nonempty_word_mask = 0U;
  EXPECT_FALSE(nalloc_hierarchical_bitmap_is_canonical(&bitmap));
}

void make_record(nalloc_chunk_page_bitmap &record,
                 std::uint16_t valid_page_count,
                 std::uint16_t free_page_count) {
  ASSERT_LE(free_page_count, valid_page_count);
  ASSERT_TRUE(
      nalloc_chunk_page_bitmap_initialize(&record, valid_page_count, false));
  if (free_page_count != 0U) {
    ASSERT_TRUE(nalloc_chunk_page_bitmap_release_run_checked(
        &record, nalloc_chunk_page_id_make(0U), free_page_count));
  }
}

TEST(ChunkDirectory, UsesCompactAlignedPointerFreeShard) {
  nalloc_chunk_directory directory{};
  EXPECT_EQ(sizeof(directory), NALLOC_CHUNK_DIRECTORY_BYTES);
  EXPECT_EQ(alignof(nalloc_chunk_directory), NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&directory) %
                NALLOC_CACHE_LINE_BYTES,
            0U);
  EXPECT_EQ(sizeof(directory) * 2U / NALLOC_CHUNK_DIRECTORY_CAPACITY, 5U);
}

TEST(ChunkDirectory, FindsClosedChunksWithoutReadingTheirRecords) {
  constexpr std::uint32_t first_chunk = 768U;
  std::array<nalloc_chunk_page_bitmap, 65> records{};
  nalloc_chunk_directory directory{};
  ASSERT_TRUE(nalloc_chunk_directory_initialize(
      &directory, nalloc_chunk_id_make(first_chunk), 65U));

  nalloc_chunk_id found = nalloc_chunk_id_invalid();
  ASSERT_TRUE(nalloc_chunk_directory_find_closed(&directory, &found));
  EXPECT_EQ(found.value, first_chunk);

  make_record(records[0], 512U, 0U);
  ASSERT_TRUE(nalloc_chunk_directory_update(&directory, records.data(),
                                            nalloc_chunk_id_make(first_chunk)));
  for (std::uint16_t local = 1U; local < 64U; ++local) {
    make_record(records[local], 512U, 512U);
    ASSERT_TRUE(nalloc_chunk_directory_update(
        &directory, records.data(), nalloc_chunk_id_make(first_chunk + local)));
  }
  ASSERT_TRUE(nalloc_chunk_directory_find_closed(&directory, &found));
  EXPECT_EQ(found.value, first_chunk + 64U);

  make_record(records[64], 137U, 137U);
  ASSERT_TRUE(nalloc_chunk_directory_update(
      &directory, records.data(), nalloc_chunk_id_make(first_chunk + 64U)));
  EXPECT_FALSE(nalloc_chunk_directory_find_closed(&directory, &found));
}

TEST(ChunkDirectory, PrefersExactPartialRunsBeforeEmptyChunks) {
  constexpr std::uint16_t chunk_count = 6U;
  constexpr std::uint32_t first_chunk = 1000U;
  std::array<nalloc_chunk_page_bitmap, chunk_count> records{};
  make_record(records[0], 512U, 512U);
  make_record(records[1], 512U, 0U);
  make_record(records[2], 512U, 100U);
  make_record(records[3], 512U, 300U);
  make_record(records[4], 128U, 128U);

  nalloc_chunk_directory directory{};
  ASSERT_TRUE(nalloc_chunk_directory_initialize(
      &directory, nalloc_chunk_id_make(first_chunk), chunk_count));
  for (std::uint16_t local = 0U; local < 5U; ++local) {
    ASSERT_TRUE(nalloc_chunk_directory_update(
        &directory, records.data(), nalloc_chunk_id_make(first_chunk + local)));
  }
  EXPECT_TRUE(nalloc_chunk_directory_is_canonical(&directory, records.data()));
  EXPECT_EQ(nalloc_chunk_directory_category(&directory,
                                            nalloc_chunk_id_make(first_chunk)),
            NALLOC_CHUNK_EMPTY);
  EXPECT_EQ(nalloc_chunk_directory_category(
                &directory, nalloc_chunk_id_make(first_chunk + 1U)),
            NALLOC_CHUNK_FULL);
  EXPECT_EQ(nalloc_chunk_directory_category(
                &directory, nalloc_chunk_id_make(first_chunk + 2U)),
            NALLOC_CHUNK_PARTIAL);
  EXPECT_EQ(nalloc_chunk_directory_category(
                &directory, nalloc_chunk_id_make(first_chunk + 5U)),
            NALLOC_CHUNK_CLOSED);

  nalloc_chunk_id found = nalloc_chunk_id_invalid();
  ASSERT_TRUE(
      nalloc_chunk_directory_find(&directory, records.data(), 50U, &found));
  EXPECT_EQ(found.value, first_chunk + 2U);
  ASSERT_TRUE(
      nalloc_chunk_directory_find(&directory, records.data(), 150U, &found));
  EXPECT_EQ(found.value, first_chunk + 3U);
  ASSERT_TRUE(
      nalloc_chunk_directory_find(&directory, records.data(), 301U, &found));
  EXPECT_EQ(found.value, first_chunk);
  ASSERT_TRUE(
      nalloc_chunk_directory_find(&directory, records.data(), 512U, &found));
  EXPECT_EQ(found.value, first_chunk);

  EXPECT_FALSE(nalloc_chunk_directory_close_empty(
      &directory, nalloc_chunk_id_make(first_chunk + 3U)));
  EXPECT_TRUE(nalloc_chunk_directory_close_empty(
      &directory, nalloc_chunk_id_make(first_chunk)));
  EXPECT_FALSE(
      nalloc_chunk_directory_find(&directory, records.data(), 301U, &found));
  ASSERT_TRUE(
      nalloc_chunk_directory_find(&directory, records.data(), 128U, &found));
  EXPECT_EQ(found.value, first_chunk + 3U);
  EXPECT_TRUE(nalloc_chunk_directory_is_canonical(&directory, records.data()));
}

TEST(ChunkDirectory, UpdatesPartialTreeAcrossCategoryTransitions) {
  constexpr std::uint32_t first_chunk = 2000U;
  std::array<nalloc_chunk_page_bitmap, 256> records{};
  nalloc_chunk_directory directory{};
  ASSERT_TRUE(nalloc_chunk_directory_initialize(
      &directory, nalloc_chunk_id_make(first_chunk), 256U));

  make_record(records[255], 137U, 90U);
  ASSERT_TRUE(nalloc_chunk_directory_update(
      &directory, records.data(), nalloc_chunk_id_make(first_chunk + 255U)));
  EXPECT_EQ(directory.partial_max_run[0], 90U);

  make_record(records[0], 512U, 120U);
  ASSERT_TRUE(nalloc_chunk_directory_update(&directory, records.data(),
                                            nalloc_chunk_id_make(first_chunk)));
  EXPECT_EQ(directory.partial_max_run[0], 120U);

  make_record(records[0], 512U, 0U);
  ASSERT_TRUE(nalloc_chunk_directory_update(&directory, records.data(),
                                            nalloc_chunk_id_make(first_chunk)));
  EXPECT_EQ(directory.partial_max_run[0], 90U);

  make_record(records[255], 137U, 137U);
  ASSERT_TRUE(nalloc_chunk_directory_update(
      &directory, records.data(), nalloc_chunk_id_make(first_chunk + 255U)));
  EXPECT_EQ(directory.partial_max_run[0], 0U);
  EXPECT_TRUE(nalloc_chunk_directory_is_canonical(&directory, records.data()));
}

TEST(ChunkDirectory, MatchesRandomDensityBiasedSelectionModel) {
  constexpr std::uint32_t first_chunk = 4000U;
  constexpr std::size_t operation_count = 5000U;
  std::array<nalloc_chunk_page_bitmap, 256> records{};
  std::array<nalloc_chunk_category, 256> categories{};
  std::array<std::uint16_t, 256> longest{};
  nalloc_chunk_directory directory{};
  ASSERT_TRUE(nalloc_chunk_directory_initialize(
      &directory, nalloc_chunk_id_make(first_chunk), 256U));
  std::uint32_t random_state = UINT32_C(0x9e3779b9);

  for (std::size_t operation = 0U; operation < operation_count; ++operation) {
    random_state ^= random_state << 13U;
    random_state ^= random_state >> 17U;
    random_state ^= random_state << 5U;
    const std::uint16_t local = static_cast<std::uint16_t>(random_state & 255U);
    if ((random_state & 7U) == 0U && categories[local] == NALLOC_CHUNK_EMPTY) {
      ASSERT_TRUE(nalloc_chunk_directory_close_empty(
          &directory, nalloc_chunk_id_make(first_chunk + local)));
      categories[local] = NALLOC_CHUNK_CLOSED;
      longest[local] = 0U;
    } else {
      const std::uint16_t valid = local == 255U ? 137U : 512U;
      const std::uint16_t free_pages =
          static_cast<std::uint16_t>(random_state % (valid + 1U));
      make_record(records[local], valid, free_pages);
      ASSERT_TRUE(nalloc_chunk_directory_update(
          &directory, records.data(),
          nalloc_chunk_id_make(first_chunk + local)));
      categories[local] = free_pages == 0U      ? NALLOC_CHUNK_FULL
                          : free_pages == valid ? NALLOC_CHUNK_EMPTY
                                                : NALLOC_CHUNK_PARTIAL;
      longest[local] = free_pages;
    }

    const std::uint16_t requested =
        static_cast<std::uint16_t>((random_state >> 8U) % 512U + 1U);
    std::uint16_t expected = UINT16_MAX;
    for (std::uint16_t candidate = 0U; candidate < 256U; ++candidate) {
      if (categories[candidate] == NALLOC_CHUNK_PARTIAL &&
          longest[candidate] >= requested) {
        expected = candidate;
        break;
      }
    }
    if (expected == UINT16_MAX) {
      for (std::uint16_t candidate = 0U; candidate < 256U; ++candidate) {
        if (categories[candidate] == NALLOC_CHUNK_EMPTY &&
            longest[candidate] >= requested) {
          expected = candidate;
          break;
        }
      }
    }
    nalloc_chunk_id found = nalloc_chunk_id_invalid();
    const bool did_find = nalloc_chunk_directory_find(
        &directory, records.data(), requested, &found);
    ASSERT_EQ(did_find, expected != UINT16_MAX);
    if (did_find) {
      EXPECT_EQ(found.value, first_chunk + expected);
    }
    ASSERT_TRUE(
        nalloc_chunk_directory_is_canonical(&directory, records.data()));
  }
}

TEST(ChunkDirectory, RejectsInvalidGeometryAndCorruptMembership) {
  nalloc_chunk_directory directory{};
  EXPECT_FALSE(
      nalloc_chunk_directory_initialize(nullptr, nalloc_chunk_id_make(0U), 1U));
  EXPECT_FALSE(nalloc_chunk_directory_initialize(
      &directory, nalloc_chunk_id_invalid(), 1U));
  EXPECT_FALSE(nalloc_chunk_directory_initialize(&directory,
                                                 nalloc_chunk_id_make(0U), 0U));
  EXPECT_FALSE(nalloc_chunk_directory_initialize(
      &directory, nalloc_chunk_id_make(UINT32_MAX - 1U), 2U));
  ASSERT_TRUE(nalloc_chunk_directory_initialize(&directory,
                                                nalloc_chunk_id_make(12U), 2U));
  std::array<nalloc_chunk_page_bitmap, 2> records{};
  make_record(records[0], 512U, 512U);
  EXPECT_FALSE(nalloc_chunk_directory_update(&directory, nullptr,
                                             nalloc_chunk_id_make(12U)));
  EXPECT_FALSE(nalloc_chunk_directory_update(&directory, records.data(),
                                             nalloc_chunk_id_make(14U)));
  EXPECT_FALSE(nalloc_chunk_directory_close_empty(&directory,
                                                  nalloc_chunk_id_make(12U)));
  ASSERT_TRUE(nalloc_chunk_directory_update(&directory, records.data(),
                                            nalloc_chunk_id_make(12U)));
  directory.categories[NALLOC_CHUNK_FULL - 1U].words[0] |= UINT64_C(1);
  EXPECT_FALSE(nalloc_chunk_directory_is_canonical(&directory, records.data()));
  EXPECT_STREQ(nalloc_chunk_category_name(NALLOC_CHUNK_CLOSED), "closed");
  EXPECT_STREQ(nalloc_chunk_category_name(NALLOC_CHUNK_FULL), "full");
  EXPECT_STREQ(nalloc_chunk_category_name(NALLOC_CHUNK_PARTIAL), "partial");
  EXPECT_STREQ(nalloc_chunk_category_name(NALLOC_CHUNK_EMPTY), "empty");
  EXPECT_STREQ(nalloc_chunk_category_name(4U), "invalid");
}

} // namespace
