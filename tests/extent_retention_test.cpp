#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/extent_plane.h"
#include "nalloc/internal/extent_retention.h"
#include "test-support/extent_head_records.h"
#include "tests/extent_reclaim_vm.h"

namespace {

using nalloc_test::extent_reclaim_backend;
using nalloc_test::ExtentReclaimVm;

class ExtentRetentionPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_extent_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED) {
      return;
    }
    runtime_ = {&layout_, &pool_, backend_};
    ready_ = nalloc_page_slot_runtime_is_canonical(&runtime_);
  }

  void TearDown() override {
    if (nalloc_extent_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_extent_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_runtime() {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap extent-retention runtime";
    }
  }

  nalloc_page_id retire_extent(std::uint32_t container_pages) {
    nalloc_page_slot_cursor slab{};
    EXPECT_TRUE(nalloc_page_slot_cursor_initialize(&slab));
    const std::size_t target_bytes =
        static_cast<std::size_t>(container_pages) * layout_.page_size;
    const std::size_t size = target_bytes - 1U;
    std::uintptr_t address = 0U;
    EXPECT_EQ(nalloc_page_slot_transition(
                  &runtime_, owner_, &slab, target_bytes,
                  NALLOC_PAGE_BACKING_PREFER_HUGE, container_pages, size,
                  layout_.page_size, &address)
                  .outcome,
              NALLOC_PAGE_SLOT_OK);
    const nalloc_page_id anchor = nalloc_slab_ref_page(slab.container);
    EXPECT_EQ(
        nalloc_page_slot_try_deallocate(&runtime_, owner_, address).outcome,
        NALLOC_PAGE_SLOT_OK);
    bool has_live = true;
    EXPECT_EQ(
        nalloc_page_slot_reconcile_owner(&runtime_, owner_, &slab, &has_live)
            .outcome,
        NALLOC_PAGE_SLOT_OK);
    EXPECT_FALSE(has_live);

    nalloc_extent_partition_route route{};
    EXPECT_EQ(
        nalloc_extent_partition_try_classify(
            layout_.geometry.profile, nalloc_geometry_chunk_id(anchor), &route),
        NALLOC_EXTENT_PARTITION_CHUNK_EXTENT);
    const std::size_t bytes =
        static_cast<std::size_t>(
            nalloc_extent_class_record_for(route.extent_class)->usable_pages) *
        layout_.page_size;
    EXPECT_EQ(nalloc_vm_protect(
                  backend_,
                  nalloc_geometry_page_address(&layout_.geometry, anchor),
                  bytes, NALLOC_VM_ACCESS_NONE),
              NALLOC_VM_OK);
    return anchor;
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_extent_pool pool_{};
  nalloc_page_slot_runtime runtime_{};
  nalloc_owner_token owner_{nalloc_owner_token_make(1U)};
  bool ready_{};
};

bool descending_cursor_step(
    const std::array<std::uint16_t, NALLOC_EXTENT_POOL_GROUP_COUNT_MAX>
        &extent_counts,
    std::uint16_t group_count, nalloc_extent_retention_cursor &cursor) {
  if (cursor.extent != 0U) {
    --cursor.extent;
    return true;
  }
  cursor.global_group =
      cursor.global_group == 0U
          ? static_cast<std::uint16_t>(group_count - 1U)
          : static_cast<std::uint16_t>(cursor.global_group - 1U);
  const std::uint16_t extent_count = extent_counts[cursor.global_group];
  if (extent_count == 0U) {
    return false;
  }
  cursor.extent = static_cast<std::uint16_t>(extent_count - 1U);
  return true;
}

TEST(ExtentRetention, CompactPolicyRejectsMalformedLimits) {
  EXPECT_EQ(sizeof(nalloc_extent_retention_policy), 8U);
  EXPECT_EQ(sizeof(nalloc_extent_retention_cursor), 4U);
  EXPECT_EQ(sizeof(nalloc_extent_retention_report), 16U);
  EXPECT_EQ(sizeof(nalloc_extent_retention_observation), 8U);

  nalloc_extent_retention_policy policy{1U, 1U, 1U, 0U};
  EXPECT_TRUE(nalloc_extent_retention_policy_is_canonical(&policy));
  policy.page_goal = NALLOC_EXTENT_RETENTION_PAGE_CAPACITY;
  policy.scan_limit = UINT16_MAX;
  policy.reclaim_limit = UINT8_MAX;
  EXPECT_TRUE(nalloc_extent_retention_policy_is_canonical(&policy));
  policy.page_goal = 0U;
  EXPECT_FALSE(nalloc_extent_retention_policy_is_canonical(&policy));
  policy.page_goal = NALLOC_EXTENT_RETENTION_PAGE_CAPACITY;
  policy.scan_limit = 0U;
  EXPECT_FALSE(nalloc_extent_retention_policy_is_canonical(&policy));
  policy.scan_limit = 1U;
  policy.reclaim_limit = 0U;
  EXPECT_FALSE(nalloc_extent_retention_policy_is_canonical(&policy));
  policy.reclaim_limit = 1U;
  policy.reserved = 1U;
  EXPECT_FALSE(nalloc_extent_retention_policy_is_canonical(&policy));
  EXPECT_FALSE(nalloc_extent_retention_policy_is_canonical(nullptr));
}

TEST_F(ExtentRetentionPlatform, ObservesOnlyEmptyExtentPhysicalPrefixes) {
  require_runtime();
  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(nalloc_extent_retention_cursor_initialize(&runtime_, &cursor));
  EXPECT_TRUE(nalloc_extent_retention_cursor_is_canonical(&runtime_, &cursor));
  nalloc_extent_retention_cursor invalid = cursor;
  invalid.global_group = UINT16_MAX;
  EXPECT_FALSE(
      nalloc_extent_retention_cursor_is_canonical(&runtime_, &invalid));
  EXPECT_FALSE(nalloc_extent_retention_cursor_is_canonical(&runtime_, nullptr));

  nalloc_extent_retention_observation observation{9U, 9U};
  ASSERT_TRUE(nalloc_extent_retention_observe(&runtime_, &observation));
  EXPECT_EQ(observation.retained_pages, 0U);
  EXPECT_EQ(observation.protected_pages, 0U);

  const nalloc_page_id small = retire_extent(8192U);
  static_cast<void>(retire_extent(16384U));
  ASSERT_TRUE(nalloc_extent_retention_observe(&runtime_, &observation));
  EXPECT_EQ(observation.retained_pages, 24576U);
  EXPECT_EQ(observation.protected_pages, 0U);

  nalloc_extent_head_record *head = nullptr;
  ASSERT_TRUE(nalloc_extent_plane_resolve(&layout_, small, &head));
  ASSERT_TRUE(nalloc_test_extent_head_corrupt_word(head, UINT64_MAX));
  ASSERT_TRUE(nalloc_extent_retention_observe(&runtime_, &observation));
  EXPECT_EQ(observation.retained_pages, 24576U);
  EXPECT_EQ(observation.protected_pages, 8192U);

  const nalloc_extent_retention_observation unchanged{9U, 9U};
  observation = unchanged;
  EXPECT_FALSE(nalloc_extent_retention_observe(nullptr, &observation));
  EXPECT_EQ(observation.retained_pages, unchanged.retained_pages);
  EXPECT_EQ(observation.protected_pages, unchanged.protected_pages);
  EXPECT_FALSE(nalloc_extent_retention_observe(&runtime_, nullptr));
}

TEST_F(ExtentRetentionPlatform, DescendingCursorMatchesIndependentTraversal) {
  require_runtime();
  nalloc_extent_pool_components pool{};
  ASSERT_TRUE(nalloc_extent_pool_resolve(&pool_, &pool));
  std::array<std::uint16_t, NALLOC_EXTENT_POOL_GROUP_COUNT_MAX> extent_counts{};
  std::uint32_t extent_count = 0U;
  for (std::uint8_t class_value = 0U; class_value < NALLOC_EXTENT_CLASS_COUNT;
       ++class_value) {
    const nalloc_extent_class_id extent_class =
        nalloc_extent_class_id_make(class_value);
    const nalloc_extent_pool_class_record span =
        pool.directory->extent_classes[class_value];
    for (std::uint16_t group = 0U; group < span.group_count; ++group) {
      nalloc_extent_class_group *records = nullptr;
      nalloc_extent_class_snapshot snapshot{};
      ASSERT_TRUE(nalloc_extent_pool_group_resolve(
          &pool_, extent_class, nalloc_extent_group_id_make(group), &records));
      ASSERT_TRUE(nalloc_extent_class_group_snapshot_read(records, &snapshot));
      const std::uint16_t global =
          static_cast<std::uint16_t>(span.first_group + group);
      extent_counts[global] = snapshot.extent_count;
      extent_count += snapshot.extent_count;
    }
  }
  ASSERT_GT(extent_count, 4095U);
  ASSERT_LT(extent_count, UINT16_MAX);

  for (std::uint8_t class_value = 0U; class_value < NALLOC_EXTENT_CLASS_COUNT;
       ++class_value) {
    const std::uint32_t class_pages =
        nalloc_extent_class_records[class_value].usable_pages;
    for (const std::uint32_t page_goal : std::array<std::uint32_t, 2U>{
             class_pages, class_value == 0U ? class_pages : class_pages - 1U}) {
      std::uint8_t expected_class = 0U;
      for (std::uint8_t inspected = 0U; inspected < NALLOC_EXTENT_CLASS_COUNT;
           ++inspected) {
        if (nalloc_extent_class_records[inspected].usable_pages > page_goal) {
          break;
        }
        expected_class = inspected;
      }
      const nalloc_extent_pool_class_record span =
          pool.directory->extent_classes[expected_class];
      nalloc_extent_retention_cursor expected{
          static_cast<std::uint16_t>(span.first_group + span.group_count - 1U),
          0U};
      expected.extent =
          static_cast<std::uint16_t>(extent_counts[expected.global_group] - 1U);
      ASSERT_TRUE(
          descending_cursor_step(extent_counts, pool.group_count, expected));

      nalloc_extent_retention_cursor cursor{};
      ASSERT_TRUE(
          nalloc_extent_retention_cursor_initialize(&runtime_, &cursor));
      const nalloc_extent_retention_policy policy{page_goal, 1U, 1U, 0U};
      const nalloc_extent_retention_report report =
          nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
      ASSERT_EQ(report.outcome, NALLOC_RETENTION_PARTIAL);
      ASSERT_EQ(report.scanned_extents, 1U);
      ASSERT_EQ(cursor.global_group, expected.global_group);
      ASSERT_EQ(cursor.extent, expected.extent);
    }
  }

  constexpr std::array<std::uint16_t, 5U> limits{1U, 63U, 257U, 4095U,
                                                 UINT16_MAX};
  for (const std::uint16_t limit : limits) {
    nalloc_extent_retention_cursor cursor{};
    ASSERT_TRUE(nalloc_extent_retention_cursor_initialize(&runtime_, &cursor));
    const nalloc_extent_retention_cursor start = cursor;
    nalloc_extent_retention_cursor expected = cursor;
    const std::uint32_t steps = std::min<std::uint32_t>(limit, extent_count);
    for (std::uint32_t step = 0U; step < steps; ++step) {
      ASSERT_TRUE(
          descending_cursor_step(extent_counts, pool.group_count, expected));
    }

    const nalloc_extent_retention_policy policy{
        NALLOC_EXTENT_RETENTION_PAGE_CAPACITY, limit, 1U, 0U};
    const nalloc_extent_retention_report report =
        nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
    EXPECT_EQ(report.scanned_extents, steps);
    EXPECT_EQ(report.reclaim_calls, 0U);
    EXPECT_EQ(report.reclaimed_pages, 0U);
    EXPECT_EQ(cursor.global_group, expected.global_group);
    EXPECT_EQ(cursor.extent, expected.extent);
    EXPECT_EQ(report.outcome, limit >= extent_count ? NALLOC_RETENTION_NO_WORK
                                                    : NALLOC_RETENTION_PARTIAL);
    if (limit >= extent_count) {
      EXPECT_EQ(cursor.global_group, start.global_group);
      EXPECT_EQ(cursor.extent, start.extent);
    }
  }

  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(nalloc_extent_retention_cursor_initialize(&runtime_, &cursor));
  nalloc_extent_retention_cursor expected = cursor;
  std::uint32_t random = UINT32_C(0x9e3779b9);
  for (std::uint16_t pass = 0U; pass < 128U; ++pass) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    const auto limit = static_cast<std::uint16_t>(1U + random % 4095U);
    for (std::uint16_t step = 0U; step < limit; ++step) {
      ASSERT_TRUE(
          descending_cursor_step(extent_counts, pool.group_count, expected));
    }
    const nalloc_extent_retention_policy policy{
        NALLOC_EXTENT_RETENTION_PAGE_CAPACITY, limit, 1U, 0U};
    const nalloc_extent_retention_report report =
        nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
    ASSERT_EQ(report.outcome, NALLOC_RETENTION_PARTIAL);
    ASSERT_EQ(report.scanned_extents, limit);
    ASSERT_EQ(cursor.global_group, expected.global_group);
    ASSERT_EQ(cursor.extent, expected.extent);
  }
}

TEST_F(ExtentRetentionPlatform, SubminimumGoalDoesNotInspectAnExtent) {
  require_runtime();
  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(nalloc_extent_retention_cursor_initialize(&runtime_, &cursor));
  const nalloc_extent_retention_cursor unchanged = cursor;
  const nalloc_extent_retention_policy policy{63U, UINT16_MAX, UINT8_MAX, 0U};
  const nalloc_extent_retention_report report =
      nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
  EXPECT_EQ(report.outcome, NALLOC_RETENTION_NO_WORK);
  EXPECT_EQ(report.scanned_extents, 0U);
  EXPECT_EQ(report.reclaim_calls, 0U);
  EXPECT_EQ(cursor.global_group, unchanged.global_group);
  EXPECT_EQ(cursor.extent, unchanged.extent);
}

TEST_F(ExtentRetentionPlatform,
       DescendingPassReclaimsTheLargerProtectedExtentFirst) {
  require_runtime();
  const nalloc_page_id small = retire_extent(8192U);
  const nalloc_page_id wider = retire_extent(16384U);
  ASSERT_TRUE(nalloc_page_id_is_valid(small));
  ASSERT_TRUE(nalloc_page_id_is_valid(wider));

  ExtentReclaimVm vm{backend_};
  const nalloc_vm_backend wrapped = extent_reclaim_backend(vm);
  const nalloc_page_slot_runtime runtime{&layout_, &pool_, &wrapped};
  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(nalloc_extent_retention_cursor_initialize(&runtime, &cursor));
  const nalloc_extent_retention_policy policy{16384U, UINT16_MAX, 8U, 0U};
  const nalloc_extent_retention_report report =
      nalloc_extent_retention_reclaim(&runtime, &policy, &cursor);
  EXPECT_EQ(report.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(report.reclaim_calls, 1U);
  EXPECT_EQ(report.reclaimed_extents, 1U);
  EXPECT_EQ(report.reclaimed_pages, 16384U);
  EXPECT_EQ(vm.decommit_calls, 1U);
  EXPECT_EQ(vm.decommit_address,
            nalloc_geometry_page_address(&layout_.geometry, wider));
}

TEST_F(ExtentRetentionPlatform, PageGoalAndCallLimitResumeWithoutOvershooting) {
  require_runtime();
  const nalloc_page_id first_anchor = retire_extent(8192U);
  const nalloc_page_id second_anchor = retire_extent(16384U);

  ExtentReclaimVm vm{backend_};
  const nalloc_vm_backend wrapped = extent_reclaim_backend(vm);
  const nalloc_page_slot_runtime runtime{&layout_, &pool_, &wrapped};
  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(nalloc_extent_retention_cursor_initialize(&runtime, &cursor));
  const nalloc_extent_retention_policy policy{24576U, UINT16_MAX, 1U, 0U};
  const nalloc_extent_retention_report first =
      nalloc_extent_retention_reclaim(&runtime, &policy, &cursor);
  EXPECT_EQ(first.outcome, NALLOC_RETENTION_PARTIAL);
  EXPECT_EQ(first.reclaim_calls, 1U);
  EXPECT_EQ(first.reclaimed_pages, 16384U);
  EXPECT_EQ(vm.decommit_calls, 1U);
  const std::uintptr_t first_decommit = vm.decommit_address;
  EXPECT_EQ(first_decommit,
            nalloc_geometry_page_address(&layout_.geometry, second_anchor));

  const nalloc_extent_retention_report second =
      nalloc_extent_retention_reclaim(&runtime, &policy, &cursor);
  EXPECT_EQ(second.outcome, NALLOC_RETENTION_PARTIAL);
  EXPECT_EQ(second.reclaim_calls, 1U);
  EXPECT_EQ(second.reclaimed_extents, 1U);
  EXPECT_EQ(second.reclaimed_pages, 8192U);
  EXPECT_EQ(vm.decommit_calls, 2U);
  EXPECT_EQ(vm.decommit_address,
            nalloc_geometry_page_address(&layout_.geometry, first_anchor));
}

TEST_F(ExtentRetentionPlatform, ClaimedExtentIsSkippedWithoutWaiting) {
  require_runtime();
  const nalloc_page_id anchor = retire_extent(8192U);
  nalloc_extent_partition_route route{};
  ASSERT_EQ(
      nalloc_extent_partition_try_classify(
          layout_.geometry.profile, nalloc_geometry_chunk_id(anchor), &route),
      NALLOC_EXTENT_PARTITION_CHUNK_EXTENT);
  nalloc_page_id claimed = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_extent_pool_try_claim_extent(
      &pool_, route.extent_class, route.group, route.extent, &claimed));
  ASSERT_EQ(claimed.value, anchor.value);

  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(nalloc_extent_retention_cursor_initialize(&runtime_, &cursor));
  const nalloc_extent_retention_policy policy{8192U, UINT16_MAX, 8U, 0U};
  const nalloc_extent_retention_report skipped =
      nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
  EXPECT_EQ(skipped.outcome, NALLOC_RETENTION_NO_WORK);
  EXPECT_EQ(skipped.reclaim_calls, 0U);
  EXPECT_EQ(skipped.reclaimed_pages, 0U);

  ASSERT_TRUE(nalloc_extent_pool_try_release_extent(&pool_, route.extent_class,
                                                    route.group, anchor));
  const nalloc_extent_retention_report reclaimed =
      nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
  EXPECT_EQ(reclaimed.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(reclaimed.reclaimed_pages, 8192U);
}

TEST_F(ExtentRetentionPlatform, ConcurrentExactClaimsAreSkippedOrReclaimed) {
  require_runtime();
  const nalloc_page_id anchor = retire_extent(8192U);
  nalloc_extent_partition_route route{};
  ASSERT_EQ(
      nalloc_extent_partition_try_classify(
          layout_.geometry.profile, nalloc_geometry_chunk_id(anchor), &route),
      NALLOC_EXTENT_PARTITION_CHUNK_EXTENT);
  nalloc_extent_pool_components pool{};
  ASSERT_TRUE(nalloc_extent_pool_resolve(&pool_, &pool));
  const nalloc_extent_pool_class_record span =
      pool.directory->extent_classes[route.extent_class.value];
  const std::uint16_t global_group =
      static_cast<std::uint16_t>(span.first_group + route.group.value);
  const nalloc_extent_retention_policy policy{8192U, 1U, 1U, 0U};

  std::atomic_bool run{true};
  std::atomic_bool claimant_ok{true};
  std::atomic_bool observer_ok{true};
  std::atomic_uint32_t observations{0U};
  std::thread claimant([&] {
    while (run.load(std::memory_order_relaxed)) {
      nalloc_page_id claimed = nalloc_page_id_invalid();
      if (nalloc_extent_pool_try_claim_extent(&pool_, route.extent_class,
                                              route.group, route.extent,
                                              &claimed)) {
        if (claimed.value != anchor.value ||
            !nalloc_extent_pool_try_release_extent(&pool_, route.extent_class,
                                                   route.group, claimed)) {
          claimant_ok.store(false, std::memory_order_relaxed);
          break;
        }
      }
    }
  });
  std::thread observer([&] {
    while (run.load(std::memory_order_relaxed)) {
      nalloc_extent_retention_observation observation{};
      if (!nalloc_extent_retention_observe(&runtime_, &observation) ||
          observation.protected_pages > observation.retained_pages) {
        observer_ok.store(false, std::memory_order_relaxed);
        break;
      }
      observations.fetch_add(1U, std::memory_order_relaxed);
    }
  });

  while (observations.load(std::memory_order_acquire) == 0U &&
         observer_ok.load(std::memory_order_relaxed)) {
    std::this_thread::yield();
  }

  bool reclaimed = false;
  for (std::uint16_t attempt = 0U; attempt < 1024U && !reclaimed; ++attempt) {
    nalloc_extent_retention_cursor cursor{global_group, route.extent.value};
    const nalloc_extent_retention_report report =
        nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
    ASSERT_TRUE(report.outcome == NALLOC_RETENTION_OK ||
                report.outcome == NALLOC_RETENTION_NO_WORK ||
                report.outcome == NALLOC_RETENTION_PARTIAL);
    reclaimed = report.reclaimed_pages == 8192U;
  }
  run.store(false, std::memory_order_relaxed);
  claimant.join();
  observer.join();
  ASSERT_TRUE(claimant_ok.load(std::memory_order_relaxed));
  ASSERT_TRUE(observer_ok.load(std::memory_order_relaxed));
  ASSERT_NE(observations.load(std::memory_order_relaxed), 0U);

  nalloc_extent_retention_cursor cursor{global_group, route.extent.value};
  const nalloc_extent_retention_report settled =
      nalloc_extent_retention_reclaim(&runtime_, &policy, &cursor);
  EXPECT_TRUE(reclaimed || settled.reclaimed_pages == 8192U);
  EXPECT_TRUE(settled.outcome == NALLOC_RETENTION_OK ||
              settled.outcome == NALLOC_RETENTION_NO_WORK ||
              settled.outcome == NALLOC_RETENTION_PARTIAL);
}

TEST_F(ExtentRetentionPlatform, VmFailureStopsAndReportsQuarantine) {
  require_runtime();
  static_cast<void>(retire_extent(8192U));

  ExtentReclaimVm vm{backend_};
  vm.decommit_status = NALLOC_VM_OUT_OF_MEMORY;
  const nalloc_vm_backend wrapped = extent_reclaim_backend(vm);
  const nalloc_page_slot_runtime runtime{&layout_, &pool_, &wrapped};
  nalloc_extent_retention_cursor cursor{};
  ASSERT_TRUE(nalloc_extent_retention_cursor_initialize(&runtime, &cursor));
  const nalloc_extent_retention_policy policy{8192U, UINT16_MAX, 8U, 0U};
  const nalloc_extent_retention_report report =
      nalloc_extent_retention_reclaim(&runtime, &policy, &cursor);
  EXPECT_EQ(report.outcome, NALLOC_RETENTION_QUARANTINED);
  EXPECT_EQ(report.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(report.reclaim_calls, 1U);
  EXPECT_EQ(report.reclaimed_extents, 0U);
  EXPECT_EQ(report.reclaimed_pages, 0U);
  EXPECT_EQ(vm.decommit_calls, 1U);
  nalloc_extent_retention_observation observation{};
  ASSERT_TRUE(nalloc_extent_retention_observe(&runtime, &observation));
  EXPECT_EQ(observation.retained_pages, 8192U);
  EXPECT_EQ(observation.protected_pages, 8192U);
}

} // namespace
