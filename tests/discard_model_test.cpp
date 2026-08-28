#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "experiments/vm/discard_model.h"

namespace {

TEST(DiscardModel, NamesMechanismsAndPoliciesExplicitly) {
  EXPECT_STREQ(nalloc_discard_mode_name(NALLOC_DISCARD_RETAIN), "retain");
  EXPECT_STREQ(nalloc_discard_mode_name(NALLOC_DISCARD_LAZY), "lazy");
  EXPECT_STREQ(nalloc_discard_mode_name(NALLOC_DISCARD_EAGER), "eager");
  EXPECT_STREQ(nalloc_discard_reclaim_mode_name(NALLOC_DISCARD_RECLAIM_NONE),
               "none");
  EXPECT_STREQ(nalloc_discard_reclaim_mode_name(NALLOC_DISCARD_RECLAIM_PAGEOUT),
               "pageout");
  EXPECT_STREQ(nalloc_discard_reclaim_mode_name(UINT8_MAX), "invalid");
  EXPECT_STREQ(nalloc_discard_mode_name(UINT8_MAX), "invalid");
  EXPECT_STREQ(nalloc_thp_mode_name(NALLOC_THP_DEFAULT), "default");
  EXPECT_STREQ(nalloc_thp_mode_name(NALLOC_THP_DISABLE), "nohuge");
  EXPECT_STREQ(nalloc_thp_mode_name(NALLOC_THP_ENABLE), "huge");
  EXPECT_STREQ(nalloc_thp_mode_name(UINT8_MAX), "invalid");
}

TEST(DiscardModel, CreatesGuardedHugeAlignedPayloadWithoutEmbeddedControl) {
  const std::size_t page_size = nalloc_system_page_size();
  ASSERT_GT(page_size, 0U);
  nalloc_discard_region region{};
  EXPECT_FALSE(nalloc_discard_region_create(0U, &region));
  EXPECT_FALSE(nalloc_discard_region_create(page_size + 1U, &region));
  EXPECT_FALSE(nalloc_discard_region_create(page_size, nullptr));

  ASSERT_TRUE(nalloc_discard_region_create(page_size * 4U, &region));
  ASSERT_NE(region.base, nullptr);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(region.base) %
                NALLOC_DISCARD_HUGE_ALIGNMENT,
            0U);
  EXPECT_NE(region.mapping_base, region.base);
  EXPECT_GE(region.mapping_bytes, region.bytes + page_size * 2U);

  ASSERT_TRUE(nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN));
  const auto *payload = static_cast<const std::uint8_t *>(region.base);
  for (std::size_t offset = 0U; offset < region.bytes; offset += page_size) {
    EXPECT_EQ(payload[offset], NALLOC_DISCARD_PATTERN);
  }

  nalloc_mapping_observation observation{};
  ASSERT_TRUE(nalloc_discard_region_observe(&region, &observation));
  EXPECT_EQ(observation.page_count, 4U);
  EXPECT_EQ(observation.resident_pages, 4U);

  nalloc_discard_region_destroy(&region);
  EXPECT_EQ(region.base, nullptr);
  EXPECT_EQ(region.mapping_base, nullptr);
}

TEST(DiscardModel, RetainPreservesEveryPayloadPage) {
  const std::size_t page_size = nalloc_system_page_size();
  nalloc_discard_region region{};
  ASSERT_TRUE(nalloc_discard_region_create(page_size * 8U, &region));
  ASSERT_TRUE(nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN));
  int error_code = -1;
  ASSERT_TRUE(
      nalloc_discard_region_apply(&region, NALLOC_DISCARD_RETAIN, &error_code));
  EXPECT_EQ(error_code, 0);

  nalloc_content_observation content{};
  ASSERT_TRUE(nalloc_discard_region_retouch(
      &region,
      nalloc_retouch_pattern{NALLOC_DISCARD_PATTERN,
                             NALLOC_DISCARD_RETOUCH_PATTERN},
      &content));
  EXPECT_EQ(content.page_count, 8U);
  EXPECT_EQ(content.preserved_pages, 8U);
  EXPECT_EQ(content.zero_pages, 0U);
  EXPECT_EQ(content.other_pages, 0U);
  nalloc_discard_region_destroy(&region);
}

TEST(DiscardModel, EagerDiscardZeroFillsOnReuse) {
  const std::size_t page_size = nalloc_system_page_size();
  nalloc_discard_region region{};
  ASSERT_TRUE(nalloc_discard_region_create(page_size * 8U, &region));
  ASSERT_TRUE(nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN));
  int error_code = -1;
  ASSERT_TRUE(
      nalloc_discard_region_apply(&region, NALLOC_DISCARD_EAGER, &error_code));
  EXPECT_EQ(error_code, 0);

  nalloc_content_observation content{};
  ASSERT_TRUE(nalloc_discard_region_retouch(
      &region,
      nalloc_retouch_pattern{NALLOC_DISCARD_PATTERN,
                             NALLOC_DISCARD_RETOUCH_PATTERN},
      &content));
  EXPECT_EQ(content.page_count, 8U);
  EXPECT_EQ(content.preserved_pages, 0U);
  EXPECT_EQ(content.zero_pages, 8U);
  EXPECT_EQ(content.other_pages, 0U);

  ASSERT_TRUE(
      nalloc_discard_region_apply(&region, NALLOC_DISCARD_EAGER, &error_code));
  std::size_t written_pages = 0U;
  ASSERT_TRUE(nalloc_discard_region_write_pages(&region, NALLOC_DISCARD_PATTERN,
                                                &written_pages));
  EXPECT_EQ(written_pages, 8U);
  nalloc_discard_region_destroy(&region);
}

TEST(DiscardModel, LazyDiscardReturnsOnlyPreservedOrZeroPages) {
  const std::size_t page_size = nalloc_system_page_size();
  nalloc_discard_region region{};
  ASSERT_TRUE(nalloc_discard_region_create(page_size * 8U, &region));
  ASSERT_TRUE(nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN));
  int error_code = -1;
  if (!nalloc_discard_region_apply(&region, NALLOC_DISCARD_LAZY, &error_code)) {
    nalloc_discard_region_destroy(&region);
    GTEST_SKIP() << "lazy discard unsupported, error=" << error_code;
  }

  nalloc_content_observation content{};
  ASSERT_TRUE(nalloc_discard_region_retouch(
      &region,
      nalloc_retouch_pattern{NALLOC_DISCARD_PATTERN,
                             NALLOC_DISCARD_RETOUCH_PATTERN},
      &content));
  EXPECT_EQ(content.page_count, 8U);
  EXPECT_EQ(content.preserved_pages + content.zero_pages, 8U);
  EXPECT_EQ(content.other_pages, 0U);
  nalloc_discard_region_destroy(&region);
}

TEST(DiscardModel, TargetedPageoutNeverInventsPayloadContent) {
  const std::size_t page_size = nalloc_system_page_size();
  nalloc_discard_region region{};
  ASSERT_TRUE(nalloc_discard_region_create(page_size * 8U, &region));
  ASSERT_TRUE(nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN));
  int error_code = -1;
  if (!nalloc_discard_region_apply(&region, NALLOC_DISCARD_LAZY, &error_code) ||
      !nalloc_discard_region_reclaim(&region, NALLOC_DISCARD_RECLAIM_PAGEOUT,
                                     &error_code)) {
    nalloc_discard_region_destroy(&region);
    GTEST_SKIP() << "lazy pageout unsupported, error=" << error_code;
  }

  nalloc_content_observation content{};
  ASSERT_TRUE(nalloc_discard_region_retouch(
      &region,
      nalloc_retouch_pattern{NALLOC_DISCARD_PATTERN,
                             NALLOC_DISCARD_RETOUCH_PATTERN},
      &content));
  EXPECT_EQ(content.page_count, 8U);
  EXPECT_EQ(content.preserved_pages + content.zero_pages, 8U);
  EXPECT_EQ(content.other_pages, 0U);
  nalloc_discard_region_destroy(&region);
}

TEST(DiscardModel, FaultDeltasAreValidatedAndMonotonic) {
  nalloc_fault_count before{};
  nalloc_fault_count after{};
  ASSERT_TRUE(nalloc_fault_count_read(&before));
  ASSERT_TRUE(nalloc_fault_count_read(&after));
  nalloc_fault_count delta{};
  ASSERT_TRUE(nalloc_fault_count_delta(after, before, &delta));
  EXPECT_EQ(delta.separate, before.separate);

  before.minor = after.minor + 1U;
  EXPECT_FALSE(nalloc_fault_count_delta(after, before, &delta));
  EXPECT_FALSE(nalloc_fault_count_delta(after, after, nullptr));
}

TEST(DiscardModel, RejectsInvalidAdvice) {
  const std::size_t page_size = nalloc_system_page_size();
  nalloc_discard_region region{};
  ASSERT_TRUE(nalloc_discard_region_create(page_size, &region));
  int error_code = 0;
  EXPECT_FALSE(nalloc_discard_region_apply(&region, UINT8_MAX, &error_code));
  EXPECT_NE(error_code, 0);
  EXPECT_TRUE(nalloc_discard_region_reclaim(
      &region, NALLOC_DISCARD_RECLAIM_NONE, &error_code));
  EXPECT_EQ(error_code, 0);
  EXPECT_FALSE(nalloc_discard_region_reclaim(&region, UINT8_MAX, &error_code));
  EXPECT_NE(error_code, 0);
  EXPECT_TRUE(nalloc_discard_region_advise_thp(&region, NALLOC_THP_DEFAULT,
                                               &error_code));
  EXPECT_FALSE(
      nalloc_discard_region_advise_thp(&region, UINT8_MAX, &error_code));
  EXPECT_NE(error_code, 0);
  nalloc_discard_region_destroy(&region);
}

} // namespace
