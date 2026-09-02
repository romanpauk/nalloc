#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/extent_class.h"
#include "test-support/extent_class_groups.h"

namespace {

constexpr std::uint32_t page_chunk_limit = NALLOC_EXTENT_PAGE_ID_CHUNK_LIMIT;

TEST(ExtentClass, FreezesCompactGeneratedGeometry) {
  EXPECT_EQ(sizeof(nalloc_extent_class_record),
            NALLOC_EXTENT_CLASS_RECORD_BYTES);
  EXPECT_EQ(sizeof(nalloc_extent_class_records), 200U);
  EXPECT_EQ(NALLOC_EXTENT_CLASS_COUNT, 25U);

  std::size_t previous = 0U;
  for (std::uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
    const auto extent_class = nalloc_extent_class_id_make(index);
    const nalloc_extent_class_record *const record =
        nalloc_extent_class_try_record(extent_class);
    ASSERT_NE(record, nullptr);
    EXPECT_TRUE(nalloc_extent_class_record_is_canonical(extent_class, record));
    EXPECT_GT(nalloc_extent_class_usable_bytes(record), previous);
    EXPECT_GE(nalloc_extent_class_stride_bytes(record),
              nalloc_extent_class_usable_bytes(record));
    EXPECT_LT(nalloc_extent_class_stride_bytes(record) -
                  nalloc_extent_class_usable_bytes(record),
              2U * 1024U * 1024U);
    previous = nalloc_extent_class_usable_bytes(record);
  }
  EXPECT_EQ(nalloc_extent_class_usable_bytes(&nalloc_extent_class_records[0]),
            NALLOC_EXTENT_CLASS_MIN_BYTES);
  EXPECT_EQ(nalloc_extent_class_usable_bytes(
                &nalloc_extent_class_records[NALLOC_EXTENT_CLASS_COUNT - 1U]),
            NALLOC_EXTENT_MAX_BYTES);
}

TEST(ExtentClass, MapsSizeAndAlignmentAgainstIndependentFirstFitModel) {
  constexpr std::size_t mib = 1024U * std::size_t{1024U};
  constexpr std::array<std::size_t, 9> alignments{
      1U,       16U,      4096U,     65536U,     2U * mib,
      4U * mib, 8U * mib, 64U * mib, 1024U * mib};
  std::uint32_t random = UINT32_C(0x9e3779b9);
  for (std::size_t iteration = 0U; iteration < 50000U; ++iteration) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    const std::size_t size =
        1U + static_cast<std::size_t>(random % NALLOC_EXTENT_MAX_BYTES);
    const std::size_t alignment = alignments[random % alignments.size()];

    std::uint8_t expected = NALLOC_EXTENT_CLASS_ID_INVALID_VALUE;
    for (std::uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
      const nalloc_extent_class_record &record =
          nalloc_extent_class_records[index];
      if (nalloc_extent_class_usable_bytes(&record) >= size &&
          nalloc_extent_class_stride_bytes(&record) % alignment == 0U) {
        expected = index;
        break;
      }
    }
    auto extent_class = nalloc_extent_class_id_invalid();
    EXPECT_EQ(nalloc_extent_class_try_map(size, alignment, &extent_class),
              expected != NALLOC_EXTENT_CLASS_ID_INVALID_VALUE);
    if (expected != NALLOC_EXTENT_CLASS_ID_INVALID_VALUE) {
      EXPECT_EQ(extent_class.value, expected);
    }
  }
}

TEST(ExtentClass, SizeOnlyMapperMatchesEveryPageBoundary) {
  const auto expected_class = [](std::size_t size) -> std::uint8_t {
    for (std::uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
      if (nalloc_extent_class_usable_bytes(
              &nalloc_extent_class_records[index]) >= size) {
        return index;
      }
    }
    return NALLOC_EXTENT_CLASS_ID_INVALID_VALUE;
  };
  constexpr std::size_t page_bytes = NALLOC_EXTENT_PAGE_BYTES;
  constexpr std::size_t maximum_pages = NALLOC_EXTENT_MAX_BYTES / page_bytes;
  for (std::size_t page_count = 1U; page_count <= maximum_pages; ++page_count) {
    const std::array<std::size_t, 2> sizes{(page_count - 1U) * page_bytes + 1U,
                                           page_count * page_bytes};
    for (const std::size_t size : sizes) {
      const std::uint8_t expected = expected_class(size);
      const nalloc_extent_class_id actual = nalloc_extent_class_map_size(size);
      if (actual.value != expected) {
        ADD_FAILURE() << "size=" << size
                      << " expected=" << static_cast<unsigned int>(expected)
                      << " actual=" << static_cast<unsigned int>(actual.value);
        return;
      }
    }
  }
}

TEST(ExtentClass, BoundsClassCapacityAndChunkTailFragmentation) {
  std::size_t previous = NALLOC_EXTENT_CLASS_MIN_BYTES;
  for (std::uint8_t index = 0U; index < NALLOC_EXTENT_CLASS_COUNT; ++index) {
    const nalloc_extent_class_record &record =
        nalloc_extent_class_records[index];
    const std::size_t capacity = nalloc_extent_class_usable_bytes(&record);
    const std::size_t request = index == 0U ? previous : previous + 1U;
    ASSERT_GE(capacity, request);
    EXPECT_LE((capacity - request) * std::size_t{1000000U} / request, 500000U);
    EXPECT_LT(nalloc_extent_class_stride_bytes(&record) - capacity,
              2U * std::size_t{1024U} * 1024U);
    previous = capacity;
  }
}

TEST(ExtentClass, UsesOneCacheLinePerIndependentClaimGroup) {
  ASSERT_TRUE(nalloc_test_extent_class_group_reset(
      0U, nalloc_extent_class_id_make(8U), nalloc_chunk_id_make(1024U),
      NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
  nalloc_extent_class_group *const group = nalloc_test_extent_class_group(0U);
  ASSERT_NE(group, nullptr);
  EXPECT_EQ(nalloc_test_extent_class_group_size(),
            NALLOC_EXTENT_CLASS_GROUP_BYTES);
  EXPECT_EQ(nalloc_test_extent_class_group_alignment(),
            NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(group) % NALLOC_CACHE_LINE_BYTES,
            0U);
  EXPECT_TRUE(nalloc_extent_class_group_atomics_are_lock_free(group));
  EXPECT_TRUE(nalloc_extent_class_group_is_canonical(group));
  nalloc_extent_class_snapshot snapshot{};
  ASSERT_TRUE(nalloc_extent_class_group_snapshot_read(group, &snapshot));
  EXPECT_EQ(snapshot.searched, 0U);
}

TEST(ExtentClass, ClaimsEveryBoundaryCountInCircularExtentOrder) {
  constexpr std::array<std::uint16_t, 6> counts{1U, 63U, 64U, 65U, 255U, 256U};
  const auto extent_class = nalloc_extent_class_id_make(7U);
  constexpr std::uint32_t stride = 2U;
  for (std::uint32_t fixture = 1U; fixture <= counts.size(); ++fixture) {
    const std::uint16_t count = counts[fixture - 1U];
    const std::uint32_t first_chunk = fixture * 1024U;
    ASSERT_TRUE(nalloc_test_extent_class_group_reset(
        fixture, extent_class, nalloc_chunk_id_make(first_chunk), count));
    nalloc_extent_class_group *const group =
        nalloc_test_extent_class_group(fixture);

    auto claimed = nalloc_extent_id_invalid();
    auto anchor = nalloc_page_id_invalid();
    ASSERT_TRUE(nalloc_extent_class_group_try_claim(
        group, nalloc_extent_id_make(static_cast<std::uint16_t>(count - 1U)),
        &claimed, &anchor));
    EXPECT_EQ(claimed.value, count - 1U);
    EXPECT_EQ(anchor.value,
              (first_chunk + (count - 1U) * stride) * NALLOC_CHUNK_PAGES);
    for (std::uint16_t expected = 0U; expected + 1U < count; ++expected) {
      ASSERT_TRUE(nalloc_extent_class_group_try_claim(
          group, nalloc_extent_id_make(static_cast<std::uint16_t>(count - 1U)),
          &claimed, &anchor));
      EXPECT_EQ(claimed.value, expected);
      EXPECT_EQ(anchor.value,
                (first_chunk + expected * stride) * NALLOC_CHUNK_PAGES);
    }
    EXPECT_FALSE(nalloc_extent_class_group_try_claim(
        group, nalloc_extent_id_make(0U), &claimed, &anchor));

    for (std::uint16_t extent = 0U; extent < count; ++extent) {
      const auto page = nalloc_page_id_make((first_chunk + extent * stride) *
                                            NALLOC_CHUNK_PAGES);
      EXPECT_TRUE(nalloc_extent_class_try_group_release(group, page));
      EXPECT_FALSE(nalloc_extent_class_try_group_release(group, page));
    }
    nalloc_extent_class_snapshot snapshot{};
    ASSERT_TRUE(nalloc_extent_class_group_snapshot_read(group, &snapshot));
    EXPECT_EQ(snapshot.available_count, count);
    EXPECT_EQ(snapshot.stride_chunks, stride);
    EXPECT_EQ(snapshot.searched, 1U);
    EXPECT_TRUE(nalloc_extent_class_group_is_canonical(group));
  }
}

TEST(ExtentClass, ExactClaimTouchesOnlyTheRequestedExtent) {
  constexpr std::uint32_t fixture = 12U;
  constexpr std::uint32_t first_chunk = 16384U;
  constexpr std::uint16_t extent_count = 65U;
  constexpr std::uint16_t extent_index = 64U;
  const auto extent_class = nalloc_extent_class_id_make(8U);
  const std::uint32_t stride =
      nalloc_extent_class_record_for(extent_class)->stride_chunks;
  ASSERT_TRUE(nalloc_test_extent_class_group_reset(
      fixture, extent_class, nalloc_chunk_id_make(first_chunk), extent_count));
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(fixture);
  auto anchor = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_extent_class_group_try_claim_extent(
      group, nalloc_extent_id_make(extent_index), &anchor));
  EXPECT_EQ(anchor.value,
            (first_chunk + extent_index * stride) * NALLOC_CHUNK_PAGES);
  EXPECT_FALSE(nalloc_extent_class_group_try_claim_extent(
      group, nalloc_extent_id_make(extent_index), &anchor));

  auto claimed = nalloc_extent_id_invalid();
  ASSERT_TRUE(nalloc_extent_class_group_try_claim(
      group, nalloc_extent_id_make(extent_index), &claimed, &anchor));
  EXPECT_EQ(claimed.value, 0U);
  EXPECT_TRUE(nalloc_extent_class_try_group_release(
      group, nalloc_page_id_make(first_chunk * NALLOC_CHUNK_PAGES)));
  EXPECT_TRUE(nalloc_extent_class_try_group_release(
      group, nalloc_page_id_make((first_chunk + extent_index * stride) *
                                 NALLOC_CHUNK_PAGES)));
}

TEST(ExtentClass, ExactlyOneConcurrentExactClaimWins) {
  constexpr std::uint32_t fixture = 13U;
  constexpr std::size_t thread_count = 16U;
  constexpr std::uint32_t first_chunk = 18432U;
  const auto extent_class = nalloc_extent_class_id_make(0U);
  ASSERT_TRUE(nalloc_test_extent_class_group_reset(
      fixture, extent_class, nalloc_chunk_id_make(first_chunk), 1U));
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(fixture);
  std::array<std::atomic_bool, thread_count> won{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      auto anchor = nalloc_page_id_invalid();
      const bool acquired = nalloc_extent_class_group_try_claim_extent(
          group, nalloc_extent_id_make(0U), &anchor);
      won[thread].store(acquired, std::memory_order_relaxed);
      if (acquired) {
        EXPECT_EQ(anchor.value, first_chunk * NALLOC_CHUNK_PAGES);
      }
    });
  }
  for (auto &thread : threads) {
    thread.join();
  }
  std::size_t winners = 0U;
  for (const auto &acquired : won) {
    winners += acquired.load(std::memory_order_relaxed) ? 1U : 0U;
  }
  EXPECT_EQ(winners, 1U);
  EXPECT_TRUE(nalloc_extent_class_try_group_release(
      group, nalloc_page_id_make(first_chunk * NALLOC_CHUNK_PAGES)));
}

TEST(ExtentClass, ClaimAndAnchorArithmeticMatchIndependentRandomModel) {
  constexpr std::uint32_t fixture = 11U;
  constexpr std::uint16_t count = 197U;
  constexpr std::uint32_t first_chunk = 12288U;
  constexpr std::uint32_t stride = 3U;
  ASSERT_TRUE(nalloc_test_extent_class_group_reset(
      fixture, nalloc_extent_class_id_make(9U),
      nalloc_chunk_id_make(first_chunk), count));
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(fixture);
  std::array<bool, count> available{};
  available.fill(true);
  std::uint32_t random = UINT32_C(0x7f4a7c15);

  for (std::size_t operation = 0U; operation < 50000U; ++operation) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    const auto hint_index = static_cast<std::uint16_t>(random % count);
    if ((random & UINT32_C(3)) != 0U) {
      const auto first =
          std::find(available.begin() + hint_index, available.end(), true);
      const auto wrapped =
          first != available.end()
              ? first
              : std::find(available.begin(), available.begin() + hint_index,
                          true);
      const bool expected =
          first != available.end() || wrapped != available.begin() + hint_index;
      auto extent = nalloc_extent_id_invalid();
      auto page = nalloc_page_id_invalid();
      EXPECT_EQ(nalloc_extent_class_group_try_claim(
                    group, nalloc_extent_id_make(hint_index), &extent, &page),
                expected);
      if (expected) {
        const auto local =
            static_cast<std::uint16_t>(wrapped - available.begin());
        EXPECT_EQ(extent.value, local);
        EXPECT_EQ(page.value,
                  (first_chunk + local * stride) * NALLOC_CHUNK_PAGES);
        available[local] = false;
      }
    } else {
      const auto page = nalloc_page_id_make(
          (first_chunk + hint_index * stride) * NALLOC_CHUNK_PAGES);
      const bool expected = !available[hint_index];
      EXPECT_EQ(nalloc_extent_class_try_group_release(group, page), expected);
      if (expected) {
        available[hint_index] = true;
      }
    }
    nalloc_extent_class_snapshot snapshot{};
    ASSERT_TRUE(nalloc_extent_class_group_snapshot_read(group, &snapshot));
    EXPECT_EQ(snapshot.available_count,
              std::count(available.begin(), available.end(), true));
    EXPECT_TRUE(nalloc_extent_class_group_is_canonical(group));
  }
}

TEST(ExtentClass, AuthoritativeLeafSurvivesStalledSummaryPublication) {
  constexpr std::uint32_t fixture = 8U;
  ASSERT_TRUE(nalloc_test_extent_class_group_reset(
      fixture, nalloc_extent_class_id_make(8U), nalloc_chunk_id_make(4096U),
      1U));
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(fixture);
  auto extent = nalloc_extent_id_invalid();
  auto anchor = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_extent_class_group_try_claim(
      group, nalloc_extent_id_make(0U), &extent, &anchor));

  ASSERT_TRUE(nalloc_test_extent_class_leaf_only_release(fixture, extent));
  EXPECT_FALSE(nalloc_extent_class_group_is_canonical(group));
  EXPECT_TRUE(nalloc_extent_class_group_try_claim(
      group, nalloc_extent_id_make(0U), &extent, &anchor));
  EXPECT_TRUE(nalloc_extent_class_group_is_canonical(group));

  ASSERT_TRUE(nalloc_test_extent_class_summary_only_publish(fixture, 0U));
  EXPECT_FALSE(nalloc_extent_class_group_is_canonical(group));
  EXPECT_FALSE(nalloc_extent_class_group_try_claim(
      group, nalloc_extent_id_make(0U), &extent, &anchor));
  EXPECT_TRUE(nalloc_extent_class_group_is_canonical(group));
}

TEST(ExtentClass, ConcurrentClaimsAreUniqueAndCrossThreadReturnsAreComplete) {
  constexpr std::uint32_t fixture = 9U;
  constexpr std::size_t thread_count = 8U;
  constexpr std::uint32_t first_chunk = 8192U;
  ASSERT_TRUE(nalloc_test_extent_class_group_reset(
      fixture, nalloc_extent_class_id_make(8U),
      nalloc_chunk_id_make(first_chunk), NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(fixture);
  std::array<std::atomic<std::uint32_t>, NALLOC_EXTENT_CLASS_GROUP_CAPACITY>
      hits{};
  std::array<nalloc_page_id, NALLOC_EXTENT_CLASS_GROUP_CAPACITY> pages{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      auto hint =
          nalloc_extent_id_make(static_cast<std::uint16_t>(thread * 31U));
      for (;;) {
        auto extent = nalloc_extent_id_invalid();
        auto page = nalloc_page_id_invalid();
        if (!nalloc_extent_class_group_try_claim(group, hint, &extent, &page)) {
          return;
        }
        hits[extent.value].fetch_add(1U, std::memory_order_relaxed);
        pages[extent.value] = page;
        hint = nalloc_extent_id_make(static_cast<std::uint16_t>(
            (extent.value + 1U) % NALLOC_EXTENT_CLASS_GROUP_CAPACITY));
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  for (const auto &hit : hits) {
    EXPECT_EQ(hit.load(std::memory_order_relaxed), 1U);
  }

  std::atomic<bool> failed{false};
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      for (std::size_t extent = thread;
           extent < NALLOC_EXTENT_CLASS_GROUP_CAPACITY;
           extent += thread_count) {
        if (!nalloc_extent_class_try_group_release(group, pages[extent])) {
          failed.store(true, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  nalloc_extent_class_snapshot snapshot{};
  ASSERT_TRUE(nalloc_extent_class_group_snapshot_read(group, &snapshot));
  EXPECT_EQ(snapshot.available_count, NALLOC_EXTENT_CLASS_GROUP_CAPACITY);
  EXPECT_TRUE(nalloc_extent_class_group_is_canonical(group));
}

TEST(ExtentClass, RejectsInvalidTableGeometryAndClaims) {
  auto extent_class = nalloc_extent_class_id_make(7U);
  EXPECT_FALSE(nalloc_extent_class_try_map(0U, 16U, &extent_class));
  EXPECT_FALSE(nalloc_extent_class_try_map(1U, 0U, &extent_class));
  EXPECT_FALSE(nalloc_extent_class_try_map(1U, 24U, &extent_class));
  EXPECT_FALSE(nalloc_extent_class_try_map(
      static_cast<std::size_t>(NALLOC_EXTENT_MAX_BYTES) + 1U, 16U,
      &extent_class));
  EXPECT_FALSE(nalloc_extent_class_try_map(1U, 16U, nullptr));
  EXPECT_EQ(nalloc_extent_class_try_record(nalloc_extent_class_id_invalid()),
            nullptr);

  nalloc_extent_class_record corrupt = nalloc_extent_class_records[7U];
  ++corrupt.stride_chunks;
  EXPECT_FALSE(nalloc_extent_class_record_is_canonical(
      nalloc_extent_class_id_make(7U), &corrupt));

  constexpr std::uint32_t fixture = 10U;
  EXPECT_FALSE(nalloc_test_extent_class_group_reset(
      fixture, nalloc_extent_class_id_invalid(), nalloc_chunk_id_make(0U), 1U));
  EXPECT_FALSE(nalloc_test_extent_class_group_reset(
      fixture, nalloc_extent_class_id_make(7U), nalloc_chunk_id_make(1U), 1U));
  EXPECT_FALSE(nalloc_test_extent_class_group_reset(
      fixture, nalloc_extent_class_id_make(24U),
      nalloc_chunk_id_make(page_chunk_limit - 512U), 2U));
  ASSERT_TRUE(nalloc_test_extent_class_group_reset(
      fixture, nalloc_extent_class_id_make(7U), nalloc_chunk_id_make(1024U),
      2U));
  nalloc_extent_class_group *const group =
      nalloc_test_extent_class_group(fixture);
  auto extent = nalloc_extent_id_make(77U);
  auto page = nalloc_page_id_make(99U);
  EXPECT_FALSE(nalloc_extent_class_group_try_claim(
      group, nalloc_extent_id_make(2U), &extent, &page));
  EXPECT_EQ(extent.value, 77U);
  EXPECT_EQ(page.value, 99U);
  EXPECT_FALSE(nalloc_extent_class_group_extent_for_anchor(
      group, nalloc_page_id_make(1024U * NALLOC_CHUNK_PAGES + 1U), &extent));
  EXPECT_FALSE(nalloc_extent_class_try_group_release(
      group, nalloc_page_id_make((1024U + 1U) * NALLOC_CHUNK_PAGES)));

  ASSERT_TRUE(nalloc_test_extent_class_set_searched(fixture, 2U));
  EXPECT_FALSE(nalloc_extent_class_group_is_canonical(group));
}

} // namespace
