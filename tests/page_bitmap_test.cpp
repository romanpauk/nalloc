#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/page_bitmap.h"

namespace {

constexpr std::uint16_t no_page = UINT16_MAX;

std::uint16_t
model_find_first_run(const std::array<bool, NALLOC_CHUNK_PAGES> &available,
                     std::uint16_t valid_page_count, std::uint16_t page_count) {
  if (page_count == 0U || page_count > valid_page_count) {
    return no_page;
  }
  std::uint16_t run = 0U;
  for (std::uint16_t page = 0U; page < valid_page_count; ++page) {
    run = available[page] ? static_cast<std::uint16_t>(run + 1U) : 0U;
    if (run == page_count) {
      return static_cast<std::uint16_t>(page + 1U - run);
    }
  }
  return no_page;
}

void model_set_run(std::array<bool, NALLOC_CHUNK_PAGES> &available,
                   std::uint16_t first_page, std::uint16_t page_count,
                   bool value) {
  std::fill_n(available.begin() + first_page, page_count, value);
}

TEST(PageBitmap, UsesTwoCacheLinesWithLeavesSeparatedFromSummaries) {
  nalloc_chunk_page_bitmap bitmap{};
  EXPECT_EQ(sizeof(bitmap), NALLOC_CHUNK_PAGE_BITMAP_BYTES);
  EXPECT_EQ(alignof(nalloc_chunk_page_bitmap), NALLOC_CACHE_LINE_BYTES);
  const auto base = reinterpret_cast<std::uintptr_t>(&bitmap);
  const auto leaves = reinterpret_cast<std::uintptr_t>(&bitmap.free_words[0]);
  const auto summaries =
      reinterpret_cast<std::uintptr_t>(&bitmap.free_prefix_by_word[0]);
  EXPECT_EQ(base % NALLOC_CACHE_LINE_BYTES, 0U);
  EXPECT_EQ(leaves, base);
  EXPECT_EQ(summaries - base, NALLOC_CACHE_LINE_BYTES);
}

TEST(PageBitmap, InitializesFullAndPartialChunksCanonically) {
  constexpr std::array<std::uint16_t, 9> page_counts{
      1U, 63U, 64U, 65U, 127U, 128U, 129U, 511U, 512U,
  };
  for (const std::uint16_t page_count : page_counts) {
    nalloc_chunk_page_bitmap bitmap{};
    ASSERT_TRUE(nalloc_chunk_page_bitmap_initialize(&bitmap, page_count, true));
    EXPECT_TRUE(nalloc_chunk_page_bitmap_is_canonical(&bitmap));
    EXPECT_EQ(nalloc_chunk_page_bitmap_available(&bitmap), page_count);
    EXPECT_EQ(bitmap.free_prefix, page_count);
    EXPECT_EQ(bitmap.free_suffix, page_count);
    EXPECT_EQ(bitmap.free_longest, page_count);
    EXPECT_EQ(bitmap.huge_page_advised, 0U);
    EXPECT_TRUE(nalloc_chunk_page_bitmap_can_allocate(&bitmap, page_count));
    EXPECT_FALSE(nalloc_chunk_page_bitmap_can_allocate(
        &bitmap, static_cast<std::uint16_t>(page_count + 1U)));

    nalloc_chunk_page_bitmap unavailable{};
    ASSERT_TRUE(
        nalloc_chunk_page_bitmap_initialize(&unavailable, page_count, false));
    EXPECT_TRUE(nalloc_chunk_page_bitmap_is_canonical(&unavailable));
    EXPECT_EQ(nalloc_chunk_page_bitmap_available(&unavailable), 0U);
    EXPECT_EQ(unavailable.free_longest, 0U);

    unavailable.huge_page_advised = 2U;
    EXPECT_FALSE(nalloc_chunk_page_bitmap_is_canonical(&unavailable));
  }
}

TEST(PageBitmap, SinglePagePathUsesLowestNonemptyWord) {
  constexpr std::uint16_t page_count = 511U;
  nalloc_chunk_page_bitmap bitmap{};
  ASSERT_TRUE(nalloc_chunk_page_bitmap_initialize(&bitmap, page_count, true));
  for (std::uint16_t expected = 0U; expected < page_count; ++expected) {
    nalloc_chunk_page_id page = nalloc_chunk_page_id_invalid();
    ASSERT_TRUE(nalloc_chunk_page_bitmap_allocate(&bitmap, &page));
    EXPECT_EQ(page.value, expected);
  }
  nalloc_chunk_page_id exhausted = nalloc_chunk_page_id_invalid();
  EXPECT_FALSE(nalloc_chunk_page_bitmap_allocate(&bitmap, &exhausted));
  EXPECT_EQ(bitmap.nonempty_word_mask, 0U);
  EXPECT_EQ(bitmap.free_longest, 0U);

  for (std::uint16_t page = page_count; page > 0U; --page) {
    EXPECT_TRUE(nalloc_chunk_page_bitmap_release_run_checked(
        &bitmap,
        nalloc_chunk_page_id_make(static_cast<std::uint16_t>(page - 1U)), 1U));
  }
  EXPECT_TRUE(nalloc_chunk_page_bitmap_is_canonical(&bitmap));
  EXPECT_EQ(bitmap.free_longest, page_count);
}

TEST(PageBitmap, SplitsCoalescesAndFindsCrossWordRuns) {
  nalloc_chunk_page_bitmap bitmap{};
  ASSERT_TRUE(nalloc_chunk_page_bitmap_initialize(&bitmap, 512U, true));

  nalloc_chunk_page_id first = nalloc_chunk_page_id_invalid();
  ASSERT_TRUE(nalloc_chunk_page_bitmap_allocate_run(&bitmap, 60U, &first));
  EXPECT_EQ(first.value, 0U);
  ASSERT_TRUE(nalloc_chunk_page_bitmap_allocate_run(&bitmap, 10U, &first));
  EXPECT_EQ(first.value, 60U);
  ASSERT_TRUE(nalloc_chunk_page_bitmap_allocate_run(&bitmap, 130U, &first));
  EXPECT_EQ(first.value, 70U);
  EXPECT_TRUE(nalloc_chunk_page_bitmap_run_is_allocated(
      &bitmap, nalloc_chunk_page_id_make(60U), 140U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_run_is_allocated(
      &bitmap, nalloc_chunk_page_id_make(200U), 1U));
  EXPECT_EQ(bitmap.free_prefix, 0U);
  EXPECT_EQ(bitmap.free_suffix, 312U);
  EXPECT_EQ(bitmap.free_longest, 312U);

  ASSERT_TRUE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(60U), 10U));
  EXPECT_EQ(bitmap.free_longest, 312U);
  ASSERT_TRUE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(0U), 60U));
  EXPECT_EQ(bitmap.free_prefix, 70U);

  ASSERT_TRUE(nalloc_chunk_page_bitmap_allocate_run(&bitmap, 65U, &first));
  EXPECT_EQ(first.value, 0U);
  ASSERT_TRUE(nalloc_chunk_page_bitmap_allocate_run(&bitmap, 5U, &first));
  EXPECT_EQ(first.value, 65U);
  EXPECT_TRUE(nalloc_chunk_page_bitmap_is_canonical(&bitmap));

  ASSERT_TRUE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(0U), 200U));
  EXPECT_EQ(bitmap.free_prefix, 512U);
  EXPECT_EQ(bitmap.free_suffix, 512U);
  EXPECT_EQ(bitmap.free_longest, 512U);

  ASSERT_TRUE(nalloc_chunk_page_bitmap_allocate_run(&bitmap, 512U, &first));
  EXPECT_EQ(first.value, 0U);
  EXPECT_EQ(bitmap.free_longest, 0U);
  ASSERT_TRUE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(0U), 512U));
  EXPECT_TRUE(nalloc_chunk_page_bitmap_is_canonical(&bitmap));
}

TEST(PageBitmap, ExactRangeClaimIsBoundedAndFailureAtomic) {
  nalloc_chunk_page_bitmap bitmap{};
  ASSERT_TRUE(nalloc_chunk_page_bitmap_initialize(&bitmap, 130U, true));
  ASSERT_TRUE(nalloc_chunk_page_bitmap_claim_run_checked(
      &bitmap, nalloc_chunk_page_id_make(60U), 10U));
  EXPECT_TRUE(nalloc_chunk_page_bitmap_run_is_allocated(
      &bitmap, nalloc_chunk_page_id_make(60U), 10U));
  EXPECT_EQ(nalloc_chunk_page_bitmap_available(&bitmap), 120U);
  EXPECT_TRUE(nalloc_chunk_page_bitmap_is_canonical(&bitmap));

  const nalloc_chunk_page_bitmap before = bitmap;
  EXPECT_FALSE(nalloc_chunk_page_bitmap_claim_run_checked(
      &bitmap, nalloc_chunk_page_id_make(59U), 2U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_claim_run_checked(
      &bitmap, nalloc_chunk_page_id_make(129U), 2U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_claim_run_checked(
      &bitmap, nalloc_chunk_page_id_invalid(), 1U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_claim_run_checked(
      &bitmap, nalloc_chunk_page_id_make(0U), 0U));
  EXPECT_EQ(std::memcmp(&bitmap, &before, sizeof(bitmap)), 0);

  ASSERT_TRUE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(60U), 10U));
  EXPECT_EQ(nalloc_chunk_page_bitmap_available(&bitmap), 130U);
}

TEST(PageBitmap, PreservesStateWhenCheckedReleaseIsInvalid) {
  nalloc_chunk_page_bitmap bitmap{};
  ASSERT_TRUE(nalloc_chunk_page_bitmap_initialize(&bitmap, 130U, true));
  nalloc_chunk_page_id first = nalloc_chunk_page_id_invalid();
  ASSERT_TRUE(nalloc_chunk_page_bitmap_allocate_run(&bitmap, 20U, &first));
  ASSERT_EQ(first.value, 0U);

  const nalloc_chunk_page_bitmap before = bitmap;
  EXPECT_FALSE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_invalid(), 1U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(130U), 1U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(120U), 11U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(0U), 0U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_release_run_checked(
      &bitmap, nalloc_chunk_page_id_make(10U), 20U));
  EXPECT_TRUE(nalloc_chunk_page_bitmap_run_is_allocated(
      &bitmap, nalloc_chunk_page_id_make(0U), 20U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_run_is_allocated(
      &bitmap, nalloc_chunk_page_id_make(10U), 20U));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_run_is_allocated(
      &bitmap, nalloc_chunk_page_id_invalid(), 1U));
  EXPECT_EQ(std::memcmp(&bitmap, &before, sizeof(bitmap)), 0);

  nalloc_chunk_page_id unchanged = nalloc_chunk_page_id_make(77U);
  EXPECT_FALSE(
      nalloc_chunk_page_bitmap_allocate_run(&bitmap, 131U, &unchanged));
  EXPECT_EQ(unchanged.value, 77U);
}

TEST(PageBitmap, MatchesIndependentRandomFirstFitModel) {
  constexpr std::uint16_t valid_page_count = 509U;
  constexpr std::size_t operation_count = 20000U;
  nalloc_chunk_page_bitmap bitmap{};
  ASSERT_TRUE(
      nalloc_chunk_page_bitmap_initialize(&bitmap, valid_page_count, true));
  std::array<bool, NALLOC_CHUNK_PAGES> available{};
  std::fill_n(available.begin(), valid_page_count, true);
  std::vector<std::pair<std::uint16_t, std::uint16_t>> live_runs;
  std::uint32_t random_state = UINT32_C(0x6d2b79f5);

  for (std::size_t operation = 0U; operation < operation_count; ++operation) {
    random_state ^= random_state << 13U;
    random_state ^= random_state >> 17U;
    random_state ^= random_state << 5U;
    const bool should_release = !live_runs.empty() && (random_state & 3U) == 0U;
    if (should_release) {
      const std::size_t index = random_state % live_runs.size();
      const auto [first, count] = live_runs[index];
      ASSERT_TRUE(nalloc_chunk_page_bitmap_release_run_checked(
          &bitmap, nalloc_chunk_page_id_make(first), count));
      model_set_run(available, first, count, true);
      live_runs[index] = live_runs.back();
      live_runs.pop_back();
    } else {
      const std::uint16_t count =
          static_cast<std::uint16_t>(random_state % 96U + 1U);
      const std::uint16_t expected =
          model_find_first_run(available, valid_page_count, count);
      nalloc_chunk_page_id first = nalloc_chunk_page_id_invalid();
      const bool allocated =
          nalloc_chunk_page_bitmap_allocate_run(&bitmap, count, &first);
      ASSERT_EQ(allocated, expected != no_page);
      if (allocated) {
        EXPECT_EQ(first.value, expected);
        model_set_run(available, first.value, count, false);
        live_runs.emplace_back(first.value, count);
      }
    }
    ASSERT_TRUE(nalloc_chunk_page_bitmap_is_canonical(&bitmap));
    EXPECT_EQ(nalloc_chunk_page_bitmap_available(&bitmap),
              std::count(available.begin(),
                         available.begin() + valid_page_count, true));
    const std::uint16_t expected_longest = [&available] {
      std::uint16_t longest = 0U;
      std::uint16_t current = 0U;
      for (std::uint16_t page = 0U; page < valid_page_count; ++page) {
        current =
            available[page] ? static_cast<std::uint16_t>(current + 1U) : 0U;
        longest = std::max(longest, current);
      }
      return longest;
    }();
    EXPECT_EQ(bitmap.free_longest, expected_longest);
  }
}

TEST(PageBitmap, RejectsInvalidInitializationAndCorruptSummaries) {
  nalloc_chunk_page_bitmap bitmap{};
  EXPECT_FALSE(nalloc_chunk_page_bitmap_initialize(nullptr, 1U, true));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_initialize(&bitmap, 0U, true));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_initialize(
      &bitmap, static_cast<std::uint16_t>(NALLOC_CHUNK_PAGES + 1U), true));
  EXPECT_FALSE(nalloc_chunk_page_bitmap_is_canonical(nullptr));
  EXPECT_EQ(nalloc_chunk_page_bitmap_available(nullptr), 0U);
  EXPECT_FALSE(nalloc_chunk_page_bitmap_can_allocate(nullptr, 1U));

  ASSERT_TRUE(nalloc_chunk_page_bitmap_initialize(&bitmap, 65U, true));
  bitmap.free_words[1] |= UINT64_C(1) << 1U;
  EXPECT_FALSE(nalloc_chunk_page_bitmap_is_canonical(&bitmap));
  bitmap.free_words[1] &= UINT64_C(1);
  bitmap.free_longest = 64U;
  EXPECT_FALSE(nalloc_chunk_page_bitmap_is_canonical(&bitmap));
}

} // namespace
