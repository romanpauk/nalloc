#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/large_zone.h"
#include "test-support/large_zone_groups.h"

namespace {

constexpr std::uint32_t page_chunk_limit =
    NALLOC_LARGE_ZONE_PAGE_ID_CHUNK_LIMIT;

TEST(LargeZone, FreezesCompactGeneratedGeometry) {
  EXPECT_EQ(sizeof(nalloc_large_zone_record), NALLOC_LARGE_ZONE_RECORD_BYTES);
  EXPECT_EQ(sizeof(nalloc_large_zone_records), 200U);
  EXPECT_EQ(NALLOC_LARGE_ZONE_COUNT, 25U);

  std::size_t previous = 0U;
  for (std::uint8_t index = 0U; index < NALLOC_LARGE_ZONE_COUNT; ++index) {
    const auto zone = nalloc_large_zone_id_make(index);
    const nalloc_large_zone_record *const record =
        nalloc_large_zone_try_record(zone);
    ASSERT_NE(record, nullptr);
    EXPECT_TRUE(nalloc_large_zone_record_is_canonical(zone, record));
    EXPECT_GT(nalloc_large_zone_usable_bytes(record), previous);
    EXPECT_GE(nalloc_large_zone_stride_bytes(record),
              nalloc_large_zone_usable_bytes(record));
    EXPECT_LT(nalloc_large_zone_stride_bytes(record) -
                  nalloc_large_zone_usable_bytes(record),
              2U * 1024U * 1024U);
    previous = nalloc_large_zone_usable_bytes(record);
  }
  EXPECT_EQ(nalloc_large_zone_usable_bytes(&nalloc_large_zone_records[0]),
            NALLOC_LARGE_ZONE_MIN_BYTES);
  EXPECT_EQ(nalloc_large_zone_usable_bytes(
                &nalloc_large_zone_records[NALLOC_LARGE_ZONE_COUNT - 1U]),
            NALLOC_LARGE_ZONE_MAX_BYTES);
}

TEST(LargeZone, MapsSizeAndAlignmentAgainstIndependentFirstFitModel) {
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
        1U + static_cast<std::size_t>(random % NALLOC_LARGE_ZONE_MAX_BYTES);
    const std::size_t alignment = alignments[random % alignments.size()];

    std::uint8_t expected = NALLOC_LARGE_ZONE_ID_INVALID_VALUE;
    for (std::uint8_t index = 0U; index < NALLOC_LARGE_ZONE_COUNT; ++index) {
      const nalloc_large_zone_record &record = nalloc_large_zone_records[index];
      if (nalloc_large_zone_usable_bytes(&record) >= size &&
          nalloc_large_zone_stride_bytes(&record) % alignment == 0U) {
        expected = index;
        break;
      }
    }
    auto zone = nalloc_large_zone_id_invalid();
    EXPECT_EQ(nalloc_large_zone_try_map(size, alignment, &zone),
              expected != NALLOC_LARGE_ZONE_ID_INVALID_VALUE);
    if (expected != NALLOC_LARGE_ZONE_ID_INVALID_VALUE) {
      EXPECT_EQ(zone.value, expected);
    }
  }
}

TEST(LargeZone, SizeOnlyMapperMatchesEveryPageBoundary) {
  const auto expected_zone = [](std::size_t size) -> std::uint8_t {
    for (std::uint8_t index = 0U; index < NALLOC_LARGE_ZONE_COUNT; ++index) {
      if (nalloc_large_zone_usable_bytes(&nalloc_large_zone_records[index]) >=
          size) {
        return index;
      }
    }
    return NALLOC_LARGE_ZONE_ID_INVALID_VALUE;
  };
  constexpr std::size_t page_bytes = NALLOC_LARGE_ZONE_PAGE_BYTES;
  constexpr std::size_t maximum_pages =
      NALLOC_LARGE_ZONE_MAX_BYTES / page_bytes;
  for (std::size_t page_count = 1U; page_count <= maximum_pages; ++page_count) {
    const std::array<std::size_t, 2> sizes{(page_count - 1U) * page_bytes + 1U,
                                           page_count * page_bytes};
    for (const std::size_t size : sizes) {
      const std::uint8_t expected = expected_zone(size);
      const nalloc_large_zone_id actual = nalloc_large_zone_map_size(size);
      if (actual.value != expected) {
        ADD_FAILURE() << "size=" << size
                      << " expected=" << static_cast<unsigned int>(expected)
                      << " actual=" << static_cast<unsigned int>(actual.value);
        return;
      }
    }
  }
}

TEST(LargeZone, BoundsCandidateCapacityAndChunkTailFragmentation) {
  std::size_t previous = NALLOC_LARGE_ZONE_MIN_BYTES;
  for (std::uint8_t index = 0U; index < NALLOC_LARGE_ZONE_COUNT; ++index) {
    const nalloc_large_zone_record &record = nalloc_large_zone_records[index];
    const std::size_t capacity = nalloc_large_zone_usable_bytes(&record);
    const std::size_t request = index == 0U ? previous : previous + 1U;
    ASSERT_GE(capacity, request);
    EXPECT_LE((capacity - request) * std::size_t{1000000U} / request, 500000U);
    EXPECT_LT(nalloc_large_zone_stride_bytes(&record) - capacity,
              2U * std::size_t{1024U} * 1024U);
    previous = capacity;
  }
}

TEST(LargeZone, UsesOneCacheLinePerIndependentClaimGroup) {
  ASSERT_TRUE(nalloc_test_large_zone_group_reset(
      0U, nalloc_large_zone_id_make(8U), nalloc_chunk_id_make(1024U),
      NALLOC_LARGE_ZONE_GROUP_CAPACITY));
  nalloc_large_zone_group *const group = nalloc_test_large_zone_group(0U);
  ASSERT_NE(group, nullptr);
  EXPECT_EQ(nalloc_test_large_zone_group_size(), NALLOC_LARGE_ZONE_GROUP_BYTES);
  EXPECT_EQ(nalloc_test_large_zone_group_alignment(), NALLOC_CACHE_LINE_BYTES);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(group) % NALLOC_CACHE_LINE_BYTES,
            0U);
  EXPECT_TRUE(nalloc_large_zone_group_atomics_are_lock_free(group));
  EXPECT_TRUE(nalloc_large_zone_group_is_canonical(group));
  nalloc_large_zone_snapshot snapshot{};
  ASSERT_TRUE(nalloc_large_zone_group_snapshot_read(group, &snapshot));
  EXPECT_EQ(snapshot.searched, 0U);
}

TEST(LargeZone, ClaimsEveryBoundaryCountInCircularExtentOrder) {
  constexpr std::array<std::uint16_t, 6> counts{1U, 63U, 64U, 65U, 255U, 256U};
  const auto zone = nalloc_large_zone_id_make(7U);
  constexpr std::uint32_t stride = 2U;
  for (std::uint32_t fixture = 1U; fixture <= counts.size(); ++fixture) {
    const std::uint16_t count = counts[fixture - 1U];
    const std::uint32_t first_chunk = fixture * 1024U;
    ASSERT_TRUE(nalloc_test_large_zone_group_reset(
        fixture, zone, nalloc_chunk_id_make(first_chunk), count));
    nalloc_large_zone_group *const group =
        nalloc_test_large_zone_group(fixture);

    auto claimed = nalloc_extent_id_invalid();
    auto anchor = nalloc_page_id_invalid();
    ASSERT_TRUE(nalloc_large_zone_group_try_claim(
        group, nalloc_extent_id_make(static_cast<std::uint16_t>(count - 1U)),
        &claimed, &anchor));
    EXPECT_EQ(claimed.value, count - 1U);
    EXPECT_EQ(anchor.value,
              (first_chunk + (count - 1U) * stride) * NALLOC_CHUNK_PAGES);
    for (std::uint16_t expected = 0U; expected + 1U < count; ++expected) {
      ASSERT_TRUE(nalloc_large_zone_group_try_claim(
          group, nalloc_extent_id_make(static_cast<std::uint16_t>(count - 1U)),
          &claimed, &anchor));
      EXPECT_EQ(claimed.value, expected);
      EXPECT_EQ(anchor.value,
                (first_chunk + expected * stride) * NALLOC_CHUNK_PAGES);
    }
    EXPECT_FALSE(nalloc_large_zone_group_try_claim(
        group, nalloc_extent_id_make(0U), &claimed, &anchor));

    for (std::uint16_t extent = 0U; extent < count; ++extent) {
      const auto page = nalloc_page_id_make((first_chunk + extent * stride) *
                                            NALLOC_CHUNK_PAGES);
      EXPECT_TRUE(nalloc_large_zone_try_group_release(group, page));
      EXPECT_FALSE(nalloc_large_zone_try_group_release(group, page));
    }
    nalloc_large_zone_snapshot snapshot{};
    ASSERT_TRUE(nalloc_large_zone_group_snapshot_read(group, &snapshot));
    EXPECT_EQ(snapshot.available_count, count);
    EXPECT_EQ(snapshot.stride_chunks, stride);
    EXPECT_EQ(snapshot.searched, 1U);
    EXPECT_TRUE(nalloc_large_zone_group_is_canonical(group));
  }
}

TEST(LargeZone, ExactClaimTouchesOnlyTheRequestedExtent) {
  constexpr std::uint32_t fixture = 12U;
  constexpr std::uint32_t first_chunk = 16384U;
  constexpr std::uint16_t extent_count = 65U;
  constexpr std::uint16_t selected = 64U;
  const auto zone = nalloc_large_zone_id_make(8U);
  const std::uint32_t stride =
      nalloc_large_zone_record_for(zone)->stride_chunks;
  ASSERT_TRUE(nalloc_test_large_zone_group_reset(
      fixture, zone, nalloc_chunk_id_make(first_chunk), extent_count));
  nalloc_large_zone_group *const group = nalloc_test_large_zone_group(fixture);
  auto anchor = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_large_zone_group_try_claim_extent(
      group, nalloc_extent_id_make(selected), &anchor));
  EXPECT_EQ(anchor.value,
            (first_chunk + selected * stride) * NALLOC_CHUNK_PAGES);
  EXPECT_FALSE(nalloc_large_zone_group_try_claim_extent(
      group, nalloc_extent_id_make(selected), &anchor));

  auto claimed = nalloc_extent_id_invalid();
  ASSERT_TRUE(nalloc_large_zone_group_try_claim(
      group, nalloc_extent_id_make(selected), &claimed, &anchor));
  EXPECT_EQ(claimed.value, 0U);
  EXPECT_TRUE(nalloc_large_zone_try_group_release(
      group, nalloc_page_id_make(first_chunk * NALLOC_CHUNK_PAGES)));
  EXPECT_TRUE(nalloc_large_zone_try_group_release(
      group, nalloc_page_id_make((first_chunk + selected * stride) *
                                 NALLOC_CHUNK_PAGES)));
}

TEST(LargeZone, ExactlyOneConcurrentExactClaimWins) {
  constexpr std::uint32_t fixture = 13U;
  constexpr std::size_t thread_count = 16U;
  constexpr std::uint32_t first_chunk = 18432U;
  const auto zone = nalloc_large_zone_id_make(0U);
  ASSERT_TRUE(nalloc_test_large_zone_group_reset(
      fixture, zone, nalloc_chunk_id_make(first_chunk), 1U));
  nalloc_large_zone_group *const group = nalloc_test_large_zone_group(fixture);
  std::array<std::atomic_bool, thread_count> won{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      auto anchor = nalloc_page_id_invalid();
      const bool acquired = nalloc_large_zone_group_try_claim_extent(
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
  EXPECT_TRUE(nalloc_large_zone_try_group_release(
      group, nalloc_page_id_make(first_chunk * NALLOC_CHUNK_PAGES)));
}

TEST(LargeZone, ClaimAndAnchorArithmeticMatchIndependentRandomModel) {
  constexpr std::uint32_t fixture = 11U;
  constexpr std::uint16_t count = 197U;
  constexpr std::uint32_t first_chunk = 12288U;
  constexpr std::uint32_t stride = 3U;
  ASSERT_TRUE(nalloc_test_large_zone_group_reset(
      fixture, nalloc_large_zone_id_make(9U), nalloc_chunk_id_make(first_chunk),
      count));
  nalloc_large_zone_group *const group = nalloc_test_large_zone_group(fixture);
  std::array<bool, count> available{};
  available.fill(true);
  std::uint32_t random = UINT32_C(0x7f4a7c15);

  for (std::size_t operation = 0U; operation < 50000U; ++operation) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    const auto candidate = static_cast<std::uint16_t>(random % count);
    if ((random & UINT32_C(3)) != 0U) {
      const auto first =
          std::find(available.begin() + candidate, available.end(), true);
      const auto wrapped = first != available.end()
                               ? first
                               : std::find(available.begin(),
                                           available.begin() + candidate, true);
      const bool expected =
          first != available.end() || wrapped != available.begin() + candidate;
      auto extent = nalloc_extent_id_invalid();
      auto page = nalloc_page_id_invalid();
      EXPECT_EQ(nalloc_large_zone_group_try_claim(
                    group, nalloc_extent_id_make(candidate), &extent, &page),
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
      const auto page = nalloc_page_id_make((first_chunk + candidate * stride) *
                                            NALLOC_CHUNK_PAGES);
      const bool expected = !available[candidate];
      EXPECT_EQ(nalloc_large_zone_try_group_release(group, page), expected);
      if (expected) {
        available[candidate] = true;
      }
    }
    nalloc_large_zone_snapshot snapshot{};
    ASSERT_TRUE(nalloc_large_zone_group_snapshot_read(group, &snapshot));
    EXPECT_EQ(snapshot.available_count,
              std::count(available.begin(), available.end(), true));
    EXPECT_TRUE(nalloc_large_zone_group_is_canonical(group));
  }
}

TEST(LargeZone, AuthoritativeLeafSurvivesStalledSummaryPublication) {
  constexpr std::uint32_t fixture = 8U;
  ASSERT_TRUE(nalloc_test_large_zone_group_reset(
      fixture, nalloc_large_zone_id_make(8U), nalloc_chunk_id_make(4096U), 1U));
  nalloc_large_zone_group *const group = nalloc_test_large_zone_group(fixture);
  auto extent = nalloc_extent_id_invalid();
  auto anchor = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_large_zone_group_try_claim(
      group, nalloc_extent_id_make(0U), &extent, &anchor));

  ASSERT_TRUE(nalloc_test_large_zone_leaf_only_release(fixture, extent));
  EXPECT_FALSE(nalloc_large_zone_group_is_canonical(group));
  EXPECT_TRUE(nalloc_large_zone_group_try_claim(
      group, nalloc_extent_id_make(0U), &extent, &anchor));
  EXPECT_TRUE(nalloc_large_zone_group_is_canonical(group));

  ASSERT_TRUE(nalloc_test_large_zone_summary_only_publish(fixture, 0U));
  EXPECT_FALSE(nalloc_large_zone_group_is_canonical(group));
  EXPECT_FALSE(nalloc_large_zone_group_try_claim(
      group, nalloc_extent_id_make(0U), &extent, &anchor));
  EXPECT_TRUE(nalloc_large_zone_group_is_canonical(group));
}

TEST(LargeZone, ConcurrentClaimsAreUniqueAndCrossThreadReturnsAreComplete) {
  constexpr std::uint32_t fixture = 9U;
  constexpr std::size_t thread_count = 8U;
  constexpr std::uint32_t first_chunk = 8192U;
  ASSERT_TRUE(nalloc_test_large_zone_group_reset(
      fixture, nalloc_large_zone_id_make(8U), nalloc_chunk_id_make(first_chunk),
      NALLOC_LARGE_ZONE_GROUP_CAPACITY));
  nalloc_large_zone_group *const group = nalloc_test_large_zone_group(fixture);
  std::array<std::atomic<std::uint32_t>, NALLOC_LARGE_ZONE_GROUP_CAPACITY>
      hits{};
  std::array<nalloc_page_id, NALLOC_LARGE_ZONE_GROUP_CAPACITY> pages{};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      auto hint =
          nalloc_extent_id_make(static_cast<std::uint16_t>(thread * 31U));
      for (;;) {
        auto extent = nalloc_extent_id_invalid();
        auto page = nalloc_page_id_invalid();
        if (!nalloc_large_zone_group_try_claim(group, hint, &extent, &page)) {
          return;
        }
        hits[extent.value].fetch_add(1U, std::memory_order_relaxed);
        pages[extent.value] = page;
        hint = nalloc_extent_id_make(static_cast<std::uint16_t>(
            (extent.value + 1U) % NALLOC_LARGE_ZONE_GROUP_CAPACITY));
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
           extent < NALLOC_LARGE_ZONE_GROUP_CAPACITY; extent += thread_count) {
        if (!nalloc_large_zone_try_group_release(group, pages[extent])) {
          failed.store(true, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  nalloc_large_zone_snapshot snapshot{};
  ASSERT_TRUE(nalloc_large_zone_group_snapshot_read(group, &snapshot));
  EXPECT_EQ(snapshot.available_count, NALLOC_LARGE_ZONE_GROUP_CAPACITY);
  EXPECT_TRUE(nalloc_large_zone_group_is_canonical(group));
}

TEST(LargeZone, RejectsInvalidTableGeometryAndClaims) {
  auto zone = nalloc_large_zone_id_make(7U);
  EXPECT_FALSE(nalloc_large_zone_try_map(0U, 16U, &zone));
  EXPECT_FALSE(nalloc_large_zone_try_map(1U, 0U, &zone));
  EXPECT_FALSE(nalloc_large_zone_try_map(1U, 24U, &zone));
  EXPECT_FALSE(nalloc_large_zone_try_map(
      static_cast<std::size_t>(NALLOC_LARGE_ZONE_MAX_BYTES) + 1U, 16U, &zone));
  EXPECT_FALSE(nalloc_large_zone_try_map(1U, 16U, nullptr));
  EXPECT_EQ(nalloc_large_zone_try_record(nalloc_large_zone_id_invalid()),
            nullptr);

  nalloc_large_zone_record corrupt = nalloc_large_zone_records[7U];
  ++corrupt.stride_chunks;
  EXPECT_FALSE(nalloc_large_zone_record_is_canonical(
      nalloc_large_zone_id_make(7U), &corrupt));

  constexpr std::uint32_t fixture = 10U;
  EXPECT_FALSE(nalloc_test_large_zone_group_reset(
      fixture, nalloc_large_zone_id_invalid(), nalloc_chunk_id_make(0U), 1U));
  EXPECT_FALSE(nalloc_test_large_zone_group_reset(
      fixture, nalloc_large_zone_id_make(7U), nalloc_chunk_id_make(1U), 1U));
  EXPECT_FALSE(nalloc_test_large_zone_group_reset(
      fixture, nalloc_large_zone_id_make(24U),
      nalloc_chunk_id_make(page_chunk_limit - 512U), 2U));
  ASSERT_TRUE(nalloc_test_large_zone_group_reset(
      fixture, nalloc_large_zone_id_make(7U), nalloc_chunk_id_make(1024U), 2U));
  nalloc_large_zone_group *const group = nalloc_test_large_zone_group(fixture);
  auto extent = nalloc_extent_id_make(77U);
  auto page = nalloc_page_id_make(99U);
  EXPECT_FALSE(nalloc_large_zone_group_try_claim(
      group, nalloc_extent_id_make(2U), &extent, &page));
  EXPECT_EQ(extent.value, 77U);
  EXPECT_EQ(page.value, 99U);
  EXPECT_FALSE(nalloc_large_zone_group_extent_for_anchor(
      group, nalloc_page_id_make(1024U * NALLOC_CHUNK_PAGES + 1U), &extent));
  EXPECT_FALSE(nalloc_large_zone_try_group_release(
      group, nalloc_page_id_make((1024U + 1U) * NALLOC_CHUNK_PAGES)));

  ASSERT_TRUE(nalloc_test_large_zone_set_searched(fixture, 2U));
  EXPECT_FALSE(nalloc_large_zone_group_is_canonical(group));
}

} // namespace
