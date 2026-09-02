#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/allocation_runtime.h"
#include "nalloc/internal/allocation_statistics.h"
#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/extent_plane.h"
#include "nalloc/internal/metadata_plane.h"

namespace {

constexpr std::uint32_t group_count = 2U;
constexpr std::uint16_t slot_count = 8U;

class AllocationRuntimePlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_node_pool_bootstrap(backend_, &layout_,
                                   {0U, group_count, 0U, slot_count}, &pool_)
                .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY ||
        nalloc_extent_pool_bootstrap(backend_, &layout_, &extent_pool_)
                .outcome != NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const auto *const record =
          nalloc_size_class_record_for(nalloc_class_id_make(value));
      density_[value] = {
          static_cast<std::uint16_t>(
              (nalloc_size_class_slot_count(record) * 3U + 3U) / 4U),
          false, 0U};
    }
    nalloc_node_pool_components node{};
    if (!nalloc_node_pool_resolve(&pool_, &layout_, &node)) {
      return;
    }
    small_ = {&layout_,
              &pool_,
              node.maintenance,
              backend_,
              density_.data(),
              &page_slots_,
              2U,
              0U};
    page_slots_ = {&layout_, &extent_pool_, backend_};
    runtime_ = {&small_, &page_slots_, nalloc_allocation_policy_default()};
    ready_ = nalloc_thread_initialize(&thread_) &&
             nalloc_thread_initialize(&peer_) &&
             nalloc_allocation_runtime_is_canonical(&runtime_);
  }

  void TearDown() override {
    if (peer_.state == NALLOC_THREAD_REGISTERED) {
      EXPECT_EQ(nalloc_thread_close(&small_, &peer_).outcome, NALLOC_SMALL_OK);
    }
    if (thread_.state == NALLOC_THREAD_REGISTERED) {
      EXPECT_EQ(nalloc_thread_close(&small_, &thread_).outcome,
                NALLOC_SMALL_OK);
    }
    if (nalloc_extent_pool_has_reservation(&extent_pool_)) {
      EXPECT_EQ(nalloc_extent_pool_release(backend_, &extent_pool_),
                NALLOC_VM_OK);
    }
    if (nalloc_node_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_node_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_runtime(bool register_peer = false) {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap allocation runtime";
    }
    ASSERT_EQ(nalloc_thread_register(&small_, 0U, &thread_).outcome,
              NALLOC_SMALL_OK);
    if (register_peer) {
      ASSERT_EQ(nalloc_thread_register(&small_, 1U, &peer_).outcome,
                NALLOC_SMALL_OK);
    }
  }

  std::uintptr_t allocate(std::size_t size, std::size_t alignment = 16U) {
    std::uintptr_t address = 0U;
    EXPECT_EQ(nalloc_allocation_try_allocate(&runtime_, &thread_, size,
                                             alignment, &address)
                  .outcome,
              NALLOC_DISPATCH_OK);
    return address;
  }

  nalloc_page_kind kind_of(std::uintptr_t address) const {
    const nalloc_page_id page =
        nalloc_geometry_page_id(&layout_.geometry, address);
    const auto descriptor_address =
        nalloc_geometry_descriptor(&layout_.geometry, page);
    // Test follows publication and intentionally inspects shadow metadata.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const auto descriptor =
        *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
    // NOLINTEND(performance-no-int-to-ptr)
    return nalloc_page_descriptor_kind(descriptor);
  }

  std::uint32_t container_of(std::uintptr_t address) const {
    const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(
        nalloc_geometry_page_id(&layout_.geometry, address));
    nalloc_extent_partition_route route{};
    EXPECT_EQ(nalloc_extent_partition_try_classify(layout_.geometry.profile,
                                                   chunk, &route),
              NALLOC_EXTENT_PARTITION_CHUNK_EXTENT);
    return chunk.value - route.chunk_offset;
  }

  // Payload test helpers deliberately retain address/size/value ordering.
  // NOLINTBEGIN(bugprone-easily-swappable-parameters)
  static void fill(std::uintptr_t address, std::size_t bytes,
                   std::uint8_t value) {
    // Tests deliberately exercise caller-visible payload contents.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    std::memset(reinterpret_cast<void *>(address), value, bytes);
    // NOLINTEND(performance-no-int-to-ptr)
  }

  static void expect_bytes(std::uintptr_t address, std::size_t bytes,
                           std::uint8_t value) {
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const auto *const payload = reinterpret_cast<const std::uint8_t *>(address);
    // NOLINTEND(performance-no-int-to-ptr)
    for (std::size_t index = 0U; index < bytes; ++index) {
      ASSERT_EQ(payload[index], value) << "payload offset " << index;
    }
  }
  // NOLINTEND(bugprone-easily-swappable-parameters)

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  nalloc_extent_pool extent_pool_{};
  std::array<nalloc_small_slab_density_policy, NALLOC_SIZE_CLASS_COUNT>
      density_{};
  nalloc_small_runtime small_{};
  nalloc_page_slot_runtime page_slots_{};
  nalloc_allocation_runtime runtime_{};
  nalloc_thread thread_{};
  nalloc_thread peer_{};
  bool ready_{};
};

TEST(AllocationRuntime, FreezesCompactCompositionAndOutcomes) {
  EXPECT_EQ(sizeof(nalloc_allocation_result), 2U);
  EXPECT_EQ(sizeof(nalloc_allocation_runtime), sizeof(void *) * 3U);
  EXPECT_FALSE(nalloc_allocation_runtime_is_canonical(nullptr));
}

TEST(AllocationStatistics, UsesOnlyCallerOwnedColdOutput) {
  EXPECT_EQ(sizeof(nalloc_allocation_owner_statistics),
            NALLOC_ALLOCATION_OWNER_STATISTICS_BYTES);
  EXPECT_EQ(sizeof(nalloc_allocation_extent_statistics),
            NALLOC_ALLOCATION_EXTENT_STATISTICS_BYTES);
  nalloc_allocation_owner_statistics owner{};
  nalloc_allocation_extent_statistics extents{};
  owner.chunk_count = 1U;
  extents.group_count = 1U;
  EXPECT_FALSE(nalloc_allocation_try_owner_statistics_snapshot(nullptr, nullptr,
                                                               &owner));
  EXPECT_FALSE(
      nalloc_allocation_try_extent_statistics_snapshot(nullptr, &extents));
  EXPECT_EQ(owner.chunk_count, 1U);
  EXPECT_EQ(extents.group_count, 1U);
}

TEST_F(AllocationRuntimePlatform, OwnerReclamationRejectsInactiveThread) {
  if (!ready_) {
    GTEST_SKIP() << "platform could not bootstrap allocation runtime";
  }
  const nalloc_retention_policy policy{0U, NALLOC_CHUNK_PAGES, 1U, 1U, 0U};
  const nalloc_retention_result inactive =
      nalloc_allocation_try_reclaim_owner(&runtime_, &thread_, &policy);
  EXPECT_EQ(inactive.outcome, NALLOC_RETENTION_INVALID);
  EXPECT_EQ(inactive.operation_status, NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(inactive.attempted_pages, 0U);

  require_runtime();
  const nalloc_retention_result missing_policy =
      nalloc_allocation_try_reclaim_owner(&runtime_, &thread_, nullptr);
  EXPECT_EQ(missing_policy.outcome, NALLOC_RETENTION_INVALID);
  EXPECT_EQ(missing_policy.operation_status, NALLOC_VM_INVALID_ARGUMENT);
}

TEST_F(AllocationRuntimePlatform,
       OwnerMaintenanceLeavesOutputUnchangedWithoutARequest) {
  require_runtime();
  nalloc_retention_result retention{};
  retention.retained_pages_observed = 17U;
  EXPECT_EQ(
      nalloc_allocation_owner_maintenance(&runtime_, &thread_, &retention),
      NALLOC_NODE_MAINTENANCE_NO_REQUEST);
  EXPECT_EQ(retention.retained_pages_observed, 17U);
}

TEST_F(AllocationRuntimePlatform,
       AllocationTransitionAnswersAReportRequestBeforeRefill) {
  require_runtime();
  nalloc_node_pool_components node{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &node));
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(node.maintenance, 0U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);

  const std::uintptr_t object = allocate(64U);
  nalloc_node_maintenance_report report{};
  ASSERT_EQ(nalloc_node_maintenance_owner_report_read(
                node.registry_records, thread_.domain.arena.owner, generation,
                &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.retained_pages, 0U);
  EXPECT_EQ(report.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(nalloc_node_maintenance_complete(node.maintenance, generation),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, object).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       OwnerMaintenanceAppliesExactReclaimAndReportsPagesRemaining) {
  require_runtime();
  const std::uintptr_t object = allocate(64U);
  nalloc_node_pool_components node{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &node));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(nalloc_page_arena_acquire_chunk(
                &thread_.domain.arena, node.claim_directory, node.claim_groups,
                node.group_count, &layout_, backend_, 0U, 0U, 2U, &chunk)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  const nalloc_page_id retained = nalloc_page_id_make(
      (chunk.value << NALLOC_CHUNK_PAGE_SHIFT) + NALLOC_CHUNK_PAGES - 1U);
  ASSERT_TRUE(nalloc_page_arena_try_claim_range(&thread_.domain.arena, &layout_,
                                                retained, 1U));
  nalloc_descriptor_span_free_state retained_state =
      NALLOC_DESCRIPTOR_SPAN_FRESH;
  ASSERT_EQ(nalloc_page_arena_prepare_reserved_range(
                &thread_.domain.arena, &layout_, backend_, retained, 1U,
                &retained_state)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  const std::uintptr_t retained_address =
      nalloc_geometry_page_address(&layout_.geometry, retained);
  ASSERT_EQ(nalloc_vm_commit(backend_, retained_address, layout_.page_size),
            NALLOC_VM_OK);
  ASSERT_TRUE(nalloc_descriptor_span_try_mark_retained(&layout_, retained, 1U));
  ASSERT_TRUE(nalloc_page_arena_try_release_range(&thread_.domain.arena,
                                                  &layout_, retained, 1U));
  ASSERT_EQ(nalloc_vm_protect(backend_, retained_address, layout_.page_size,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  const nalloc_retention_policy bounds{0U, 1U, 1U, 1U, 0U};
  const nalloc_retention_policy policy{0U, 1U, 1U, 1U, 0U};
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                node.maintenance, node.registry_records, 1U, 0U, &bounds,
                &policy, 0U, &generation),
            NALLOC_NODE_MAINTENANCE_READY);

  nalloc_retention_result retention{};
  ASSERT_EQ(
      nalloc_allocation_owner_maintenance(&runtime_, &thread_, &retention),
      NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(retention.retained_pages_observed, 1U);
  EXPECT_EQ(retention.reclaimed_pages, 1U);
  EXPECT_EQ(retention.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(kind_of(retained_address), NALLOC_PAGE_KIND_UNUSED);

  nalloc_node_maintenance_report report{};
  ASSERT_EQ(nalloc_node_maintenance_owner_report_read(
                node.registry_records, thread_.domain.arena.owner, generation,
                &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.retained_pages, 0U);
  EXPECT_EQ(report.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(nalloc_node_maintenance_complete(node.maintenance, generation),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, object).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       OwnerReportDrainsRemoteQueuedSlabAndPreservesLiveSlab) {
  require_runtime(true);
  const nalloc_class_id size_class = nalloc_size_class_map_small(64U);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  std::vector<std::uintptr_t> first_slab;
  first_slab.reserve(nalloc_size_class_slot_count(record));
  for (std::uint16_t slot = 0U; slot < nalloc_size_class_slot_count(record);
       ++slot) {
    first_slab.push_back(allocate(64U));
  }
  const nalloc_page_id first_anchor =
      nalloc_geometry_page_id(&layout_.geometry, first_slab.front());
  const std::uintptr_t live = allocate(64U);
  const nalloc_page_id live_page =
      nalloc_geometry_page_id(&layout_.geometry, live);
  ASSERT_NE(first_anchor.value, live_page.value);

  for (const std::uintptr_t object : first_slab) {
    ASSERT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &peer_, object).outcome,
        NALLOC_DISPATCH_OK);
  }
  const std::size_t slab_bytes =
      static_cast<std::size_t>(record->slab_pages) * layout_.page_size;
  const std::uintptr_t first_payload =
      nalloc_geometry_page_address(&layout_.geometry, first_anchor);
  ASSERT_EQ(nalloc_vm_protect(backend_, first_payload, slab_bytes,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  nalloc_node_pool_components node{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &node));
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(node.maintenance, 0U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_allocation_owner_maintenance(&runtime_, &thread_, nullptr),
            NALLOC_NODE_MAINTENANCE_READY);

  EXPECT_EQ(kind_of(first_payload), NALLOC_PAGE_KIND_RETAINED);
  EXPECT_EQ(kind_of(live), NALLOC_PAGE_KIND_SLAB);
  nalloc_node_maintenance_report report{};
  ASSERT_EQ(nalloc_node_maintenance_owner_report_read(
                node.registry_records, thread_.domain.arena.owner, generation,
                &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.retained_pages, 0U);
  EXPECT_EQ(report.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(nalloc_node_maintenance_complete(node.maintenance, generation),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(nalloc_allocation_try_deallocate(&runtime_, &thread_, live).outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       OwnerReclaimReturnsAnEmptySlabToItsSharedContainer) {
  require_runtime();
  const nalloc_class_id size_class = nalloc_size_class_map_small(64U);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  const std::uintptr_t object = allocate(64U);
  const nalloc_page_id anchor =
      nalloc_geometry_page_id(&layout_.geometry, object);
  ASSERT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, object).outcome,
      NALLOC_DISPATCH_OK);
  const std::size_t slab_bytes =
      static_cast<std::size_t>(record->slab_pages) * layout_.page_size;
  const std::uintptr_t payload =
      nalloc_geometry_page_address(&layout_.geometry, anchor);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, payload, slab_bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  nalloc_node_pool_components node{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &node));
  const nalloc_retention_policy bounds{0U, record->slab_pages, 1U, 1U, 0U};
  const nalloc_retention_policy policy = bounds;
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_reclaim_request(
                node.maintenance, node.registry_records, 1U, 0U, &bounds,
                &policy, 0U, &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  nalloc_retention_result retention{};
  ASSERT_EQ(
      nalloc_allocation_owner_maintenance(&runtime_, &thread_, &retention),
      NALLOC_NODE_MAINTENANCE_READY);

  EXPECT_EQ(retention.retained_pages_observed, 0U);
  EXPECT_EQ(retention.reclaimed_pages, 0U);
  EXPECT_EQ(kind_of(payload), NALLOC_PAGE_KIND_RETAINED);
  EXPECT_TRUE(
      nalloc_slab_ref_is_exhausted(thread_.small.slab[size_class.value]));
  nalloc_node_maintenance_report report{};
  ASSERT_EQ(nalloc_node_maintenance_owner_report_read(
                node.registry_records, thread_.domain.arena.owner, generation,
                &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.retained_pages, 0U);
  EXPECT_EQ(nalloc_node_maintenance_complete(node.maintenance, generation),
            NALLOC_NODE_MAINTENANCE_READY);
}

TEST_F(AllocationRuntimePlatform,
       OwnerReportReconcilesEmptyVariableContainerIntoSharedRetention) {
  require_runtime();
  const std::size_t request = layout_.page_size * 16U - 1U;
  const std::uintptr_t object = allocate(request);
  std::size_t usable = 0U;
  ASSERT_TRUE(nalloc_allocation_try_usable_size(&runtime_, object, &usable));
  ASSERT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, object).outcome,
      NALLOC_DISPATCH_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, object, usable, NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  nalloc_allocation_extent_statistics before{};
  ASSERT_TRUE(
      nalloc_allocation_try_extent_statistics_snapshot(&runtime_, &before));
  ASSERT_FALSE(nalloc_slab_ref_is_exhausted(thread_.page_slots.container));

  nalloc_node_pool_components node{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &node));
  std::uint32_t generation = 0U;
  ASSERT_EQ(nalloc_node_maintenance_publish_report_request(node.maintenance, 0U,
                                                           &generation),
            NALLOC_NODE_MAINTENANCE_READY);
  ASSERT_EQ(nalloc_allocation_owner_maintenance(&runtime_, &thread_, nullptr),
            NALLOC_NODE_MAINTENANCE_READY);

  nalloc_allocation_extent_statistics after{};
  ASSERT_TRUE(
      nalloc_allocation_try_extent_statistics_snapshot(&runtime_, &after));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread_.page_slots.container));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread_.page_slots.reuse_head));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread_.page_slots.reuse_tail));
  EXPECT_EQ(thread_.page_slots.cursor.available_slots, 0U);
  EXPECT_EQ(thread_.page_slots.local_return_count, 0U);
  EXPECT_EQ(after.available_extents, before.available_extents + 1U);
  EXPECT_EQ(after.retained_extents, before.retained_extents);
  EXPECT_GE(after.retained_payload_pages, usable / layout_.page_size);
  nalloc_node_maintenance_report report{};
  ASSERT_EQ(nalloc_node_maintenance_owner_report_read(
                node.registry_records, thread_.domain.arena.owner, generation,
                &report),
            NALLOC_NODE_MAINTENANCE_READY);
  EXPECT_EQ(report.retained_pages, 0U);
  EXPECT_EQ(nalloc_node_maintenance_complete(node.maintenance, generation),
            NALLOC_NODE_MAINTENANCE_READY);
}

TEST_F(AllocationRuntimePlatform,
       ReturnedVariableContainerSuppliesTheNextSmallSlab) {
  require_runtime();
  const std::uintptr_t variable = allocate(layout_.page_size * 64U - 1U);
  const nalloc_page_id container =
      nalloc_slab_ref_page(thread_.page_slots.container);
  ASSERT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, variable).outcome,
      NALLOC_DISPATCH_OK);

  const std::uintptr_t small = allocate(64U);
  const nalloc_page_id small_page =
      nalloc_geometry_page_id(&layout_.geometry, small);
  EXPECT_GE(small_page.value, container.value);
  EXPECT_LT(small_page.value, container.value + NALLOC_PAGE_CONTAINER_PAGES);
  EXPECT_EQ(kind_of(small), NALLOC_PAGE_KIND_SLAB);
  EXPECT_EQ(thread_.domain.arena.chunk_count, 0U);

  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, small).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_thread_retire_empty(&small_, &thread_).outcome,
            NALLOC_SMALL_OK);
}

TEST_F(AllocationRuntimePlatform,
       EmptySmallSlabPagesSupplyTheNextVariableRange) {
  require_runtime();
  const std::uintptr_t small = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  const nalloc_page_id small_page =
      nalloc_geometry_page_id(&layout_.geometry, small);
  EXPECT_TRUE(nalloc_small_slabs_has_shared(&thread_.small));
  ASSERT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, small).outcome,
      NALLOC_DISPATCH_OK);

  const std::uintptr_t medium = allocate(std::size_t{128U} * 1024U);
  const nalloc_page_id medium_page =
      nalloc_geometry_page_id(&layout_.geometry, medium);
  nalloc_extent_partition_route small_route{};
  nalloc_extent_partition_route medium_route{};
  ASSERT_EQ(nalloc_extent_partition_try_classify(
                layout_.geometry.profile, nalloc_geometry_chunk_id(small_page),
                &small_route),
            NALLOC_EXTENT_PARTITION_CHUNK_EXTENT);
  ASSERT_EQ(nalloc_extent_partition_try_classify(
                layout_.geometry.profile, nalloc_geometry_chunk_id(medium_page),
                &medium_route),
            NALLOC_EXTENT_PARTITION_CHUNK_EXTENT);
  EXPECT_EQ(
      nalloc_geometry_chunk_id(small_page).value - small_route.chunk_offset,
      nalloc_geometry_chunk_id(medium_page).value - medium_route.chunk_offset);
  EXPECT_FALSE(nalloc_small_slabs_has_shared(&thread_.small));

  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, medium).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       AbandonedSharedSmallSlabRetiresAfterRemoteReturn) {
  require_runtime(true);
  const std::uintptr_t small = allocate(64U);
  EXPECT_EQ(thread_.domain.arena.chunk_count, 0U);
  ASSERT_EQ(nalloc_thread_abandon(&small_, &thread_).outcome, NALLOC_SMALL_OK);
  ASSERT_EQ(nalloc_allocation_try_deallocate(&runtime_, &peer_, small).outcome,
            NALLOC_DISPATCH_OK);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&small_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  EXPECT_EQ(kind_of(small), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       FirstSmallTransitionReclaimsExcessVariableContainers) {
  require_runtime();
  const std::size_t request = layout_.page_size * 32U - 1U;
  std::array<std::uintptr_t, 17U> variables{};
  for (std::uintptr_t &variable : variables) {
    variable = allocate(request);
  }
  const std::uintptr_t first = variables.front();
  const nalloc_page_id first_container =
      nalloc_geometry_page_id(&layout_.geometry, first);
  const std::uintptr_t second = variables.back();
  const nalloc_page_id second_container =
      nalloc_slab_ref_page(thread_.page_slots.container);
  for (const std::uintptr_t variable : variables) {
    ASSERT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, variable).outcome,
        NALLOC_DISPATCH_OK);
  }
  ASSERT_EQ(nalloc_vm_protect(backend_,
                              nalloc_geometry_page_address(&layout_.geometry,
                                                           first_container),
                              NALLOC_PAGE_SLOT_MEDIUM_CONTAINER_BYTES,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_,
                              nalloc_geometry_page_address(&layout_.geometry,
                                                           second_container),
                              NALLOC_PAGE_SLOT_MEDIUM_CONTAINER_BYTES,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  const std::uintptr_t small = allocate(64U);
  EXPECT_FALSE(nalloc_slab_ref_is_exhausted(thread_.page_slots.container));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread_.page_slots.reuse_head));
  EXPECT_EQ(kind_of(first), NALLOC_PAGE_KIND_RETAINED);
  EXPECT_EQ(kind_of(second), NALLOC_PAGE_KIND_RETAINED);

  nalloc_allocation_extent_statistics statistics{};
  ASSERT_TRUE(
      nalloc_allocation_try_extent_statistics_snapshot(&runtime_, &statistics));
  EXPECT_EQ(statistics.retained_payload_pages,
            NALLOC_PAGE_CONTAINER_PAGES - 4U);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, small).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       OwnerReclamationAffectsOnlyRetainedOrdinaryPages) {
  require_runtime();
  const std::uintptr_t small = allocate(64U);
  const nalloc_page_id small_page =
      nalloc_geometry_page_id(&layout_.geometry, small);
  const std::uintptr_t small_payload =
      nalloc_geometry_page_address(&layout_.geometry, small_page);

  /* Establish the first page-container epoch while the small chunk is
   * live. The portable phase boundary must not consume the retained chunk this
   * test creates below for the explicit owner-reclamation assertion. */
  const std::size_t large_size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::uintptr_t large_address = allocate(large_size);
  std::size_t large_usable = 0U;
  ASSERT_TRUE(nalloc_allocation_try_usable_size(&runtime_, large_address,
                                                &large_usable));
  ASSERT_EQ(nalloc_allocation_try_deallocate(&runtime_, &thread_, large_address)
                .outcome,
            NALLOC_DISPATCH_OK);

  nalloc_node_pool_components components{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &components));
  nalloc_chunk_id retained_chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(nalloc_page_arena_acquire_chunk(
                &thread_.domain.arena, components.claim_directory,
                components.claim_groups, components.group_count, &layout_,
                backend_, 0U, 0U, 2U, &retained_chunk)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  const nalloc_page_id retained =
      nalloc_page_id_make(retained_chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  ASSERT_TRUE(nalloc_page_arena_try_claim_range(&thread_.domain.arena, &layout_,
                                                retained, NALLOC_CHUNK_PAGES));
  nalloc_descriptor_span_free_state retained_state =
      NALLOC_DESCRIPTOR_SPAN_FRESH;
  ASSERT_EQ(nalloc_page_arena_prepare_reserved_range(
                &thread_.domain.arena, &layout_, backend_, retained,
                NALLOC_CHUNK_PAGES, &retained_state)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  const std::size_t whole_chunk_bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  const std::uintptr_t retained_payload =
      nalloc_geometry_page_address(&layout_.geometry, retained);
  ASSERT_EQ(nalloc_vm_commit(backend_, retained_payload, whole_chunk_bytes),
            NALLOC_VM_OK);
  ASSERT_TRUE(nalloc_descriptor_span_try_mark_retained(&layout_, retained,
                                                       NALLOC_CHUNK_PAGES));
  ASSERT_TRUE(nalloc_page_arena_try_release_range(
      &thread_.domain.arena, &layout_, retained, NALLOC_CHUNK_PAGES));

  ASSERT_EQ(nalloc_vm_protect(backend_, small_payload, layout_.page_size,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, retained_payload, whole_chunk_bytes,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, large_address, large_usable,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  nalloc_allocation_owner_statistics owner_before{};
  nalloc_allocation_extent_statistics page_slots_before{};
  ASSERT_TRUE(nalloc_allocation_try_owner_statistics_snapshot(
      &runtime_, &thread_.domain, &owner_before));
  ASSERT_TRUE(nalloc_allocation_try_extent_statistics_snapshot(
      &runtime_, &page_slots_before));
  ASSERT_EQ(owner_before.ordinary_retained_pages, NALLOC_CHUNK_PAGES);
  const nalloc_slab_ref page_slots_reference = thread_.page_slots.container;
  ASSERT_FALSE(nalloc_slab_ref_is_exhausted(page_slots_reference));
  EXPECT_EQ(page_slots_before.live_extents, 0U);

  const nalloc_retention_policy policy{0U, NALLOC_CHUNK_PAGES,
                                       NALLOC_CHUNK_PAGES, 1U, 0U};
  const nalloc_retention_result reclaimed =
      nalloc_allocation_try_reclaim_owner(&runtime_, &thread_, &policy);
  EXPECT_EQ(reclaimed.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(reclaimed.retained_pages_observed, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(reclaimed.reclaimed_pages, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(reclaimed.reclaimed_runs, 1U);
  EXPECT_EQ(kind_of(retained_payload), NALLOC_PAGE_KIND_UNUSED);

  nalloc_allocation_owner_statistics owner_after{};
  nalloc_allocation_extent_statistics page_slots_after{};
  ASSERT_TRUE(nalloc_allocation_try_owner_statistics_snapshot(
      &runtime_, &thread_.domain, &owner_after));
  ASSERT_TRUE(nalloc_allocation_try_extent_statistics_snapshot(
      &runtime_, &page_slots_after));
  EXPECT_EQ(owner_after.ordinary_retained_pages, 0U);
  EXPECT_EQ(owner_after.small_live_objects, 0U);
  EXPECT_EQ(page_slots_after.retained_extents,
            page_slots_before.retained_extents);
  EXPECT_EQ(page_slots_after.retained_payload_pages,
            page_slots_before.retained_payload_pages);

  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, small).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, DispatchesAllRegimesAndReportsUsableSize) {
  require_runtime();
  const std::size_t medium_limit =
      nalloc_allocation_policy_medium_limit(runtime_.policy);
  const std::array<std::size_t, 3U> requests{
      64U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U, medium_limit + 1U};
  const std::array<nalloc_page_kind, 3U> expected_kinds{
      NALLOC_PAGE_KIND_SLAB, NALLOC_PAGE_KIND_SLOT_RANGE,
      NALLOC_PAGE_KIND_SLOT_RANGE};

  for (std::size_t index = 0U; index < requests.size(); ++index) {
    const std::uintptr_t address = allocate(requests[index]);
    ASSERT_NE(address, 0U);
    EXPECT_EQ(kind_of(address), expected_kinds[index]);
    std::size_t usable = 0U;
    ASSERT_TRUE(nalloc_allocation_try_usable_size(&runtime_, address, &usable));
    EXPECT_GE(usable, requests[index]);
    if (expected_kinds[index] == NALLOC_PAGE_KIND_SLOT_RANGE) {
      EXPECT_EQ(usable % layout_.page_size, 0U);
      EXPECT_LT(usable - requests[index], layout_.page_size);
    }
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
        NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform,
       MediumPolicyConsumesTheSharedVariableSlotSlab) {
  require_runtime();
  const std::size_t exact_size = layout_.page_size * 9U - 1U;
  const std::uintptr_t first = allocate(exact_size);
  const std::uintptr_t second = allocate(exact_size);
  ASSERT_EQ(kind_of(first), NALLOC_PAGE_KIND_SLOT_RANGE);
  ASSERT_EQ(kind_of(second), NALLOC_PAGE_KIND_SLOT_RANGE);
  EXPECT_EQ(first - second, layout_.page_size * 9U);
  EXPECT_EQ(thread_.page_slots.cursor.available_slots,
            NALLOC_PAGE_CONTAINER_PAGES - 18U);

  const std::uintptr_t mismatch = allocate(layout_.page_size * 10U - 1U);
  EXPECT_EQ(kind_of(mismatch), NALLOC_PAGE_KIND_SLOT_RANGE);
  EXPECT_EQ(second - mismatch, layout_.page_size * 10U);
  EXPECT_EQ(thread_.page_slots.cursor.available_slots,
            NALLOC_PAGE_CONTAINER_PAGES - 28U);

  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, second).outcome,
      NALLOC_DISPATCH_OK);
  const std::uintptr_t reused = allocate(exact_size);
  EXPECT_EQ(reused, mismatch - layout_.page_size * 9U);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, first).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, reused).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, mismatch).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       FirstMediumContainerPrimesUpperSmallBitmapPages) {
  require_runtime();
  const std::uintptr_t medium = allocate(layout_.page_size * 32U);
  const nalloc_page_id container =
      nalloc_slab_ref_page(thread_.page_slots.container);
  constexpr std::array<nalloc_geometry_region_kind, 2U> bitmap_regions{
      static_cast<nalloc_geometry_region_kind>(NALLOC_GEOMETRY_REGION_LOCAL),
      static_cast<nalloc_geometry_region_kind>(NALLOC_GEOMETRY_REGION_REMOTE)};
  std::uint32_t anchor_count = 0U;
  for (std::uint32_t offset = 0U; offset < NALLOC_PAGE_CONTAINER_PAGES;
       offset += NALLOC_SIZE_CLASS_MAX_SLAB_PAGES) {
    const nalloc_page_id anchor = nalloc_page_id_make(container.value + offset);
    for (const nalloc_geometry_region_kind region : bitmap_regions) {
      nalloc_geometry_slab_commit_location location{};
      ASSERT_TRUE(nalloc_geometry_layout_try_slab_commit_location(
          &layout_, region, anchor, &location));
      EXPECT_TRUE(nalloc_metadata_deep_page_is_ready(&location));
    }
    ++anchor_count;
  }
  EXPECT_EQ(anchor_count, 32U);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, medium).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       FirstUseOfAnotherSmallClassRepurposesOneEmptySlab) {
  require_runtime();
  constexpr std::size_t object_count = 512U;
  std::array<std::uintptr_t, object_count> objects{};
  for (std::uintptr_t &object : objects) {
    object = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  }
  const nalloc_page_id container =
      nalloc_slab_ref_page(thread_.page_slots.container);
  const std::uint32_t slab_count = thread_.small.shared_slab_count;
  ASSERT_EQ(slab_count, 32U);
  for (const std::uintptr_t object : objects) {
    ASSERT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, object).outcome,
              NALLOC_DISPATCH_OK);
  }

  const std::uintptr_t smaller = allocate(64U);
  const nalloc_page_id smaller_page =
      nalloc_geometry_page_id(&layout_.geometry, smaller);
  EXPECT_EQ(nalloc_slab_ref_page(thread_.page_slots.container).value,
            container.value);
  EXPECT_LT(smaller_page.value - container.value, NALLOC_PAGE_CONTAINER_PAGES);
  EXPECT_EQ(thread_.small.shared_slab_count, slab_count);
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, smaller).outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       MediumPolicyLocalLifoFreeRewindsSharedCursorWithoutTransition) {
  require_runtime();
  const std::size_t size = layout_.page_size * 256U - 1U;
  const std::uintptr_t first = allocate(size);
  const nalloc_slab_cursor after_allocate = thread_.page_slots.cursor;
  ASSERT_EQ(kind_of(first), NALLOC_PAGE_KIND_SLOT_RANGE);
  ASSERT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, first).outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(kind_of(first), NALLOC_PAGE_KIND_RETAINED);
  EXPECT_EQ(thread_.page_slots.cursor.next_slot.value,
            after_allocate.next_slot.value + 256U);
  EXPECT_EQ(thread_.page_slots.cursor.available_slots,
            after_allocate.available_slots + 256U);

  const std::uintptr_t reused = allocate(size);
  EXPECT_EQ(reused, first);
  EXPECT_EQ(thread_.page_slots.cursor.next_slot.value,
            after_allocate.next_slot.value);
  EXPECT_EQ(thread_.page_slots.cursor.available_slots,
            after_allocate.available_slots);
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, reused).outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       VariableSlotsCoalesceAdjacentOwnerLocalFifoReturns) {
  require_runtime();
  constexpr std::size_t page_count = 512U;
  constexpr std::size_t allocation_count = 4U;
  const std::size_t size = layout_.page_size * page_count;
  std::array<std::uintptr_t, allocation_count> first{};
  for (std::uintptr_t &address : first) {
    address = allocate(size);
  }
  const nalloc_page_id container =
      nalloc_slab_ref_page(thread_.page_slots.container);

  for (std::size_t index = 0U; index < first.size(); ++index) {
    ASSERT_EQ(
        nalloc_allocation_deallocate(&runtime_, &thread_, first[index]).outcome,
        NALLOC_DISPATCH_OK);
    EXPECT_EQ(thread_.page_slots.local_return_count,
              index + 1U == first.size()
                  ? 0U
                  : static_cast<std::uint32_t>(index + 1U));
  }

  EXPECT_EQ(thread_.page_slots.cursor.next_slot.value,
            container.value + NALLOC_PAGE_CONTAINER_PAGES);
  EXPECT_EQ(thread_.page_slots.cursor.available_slots,
            NALLOC_PAGE_CONTAINER_PAGES);
  for (const std::uintptr_t address : first) {
    EXPECT_EQ(kind_of(address), NALLOC_PAGE_KIND_RETAINED);
  }

  std::array<std::uintptr_t, allocation_count> second{};
  for (std::size_t index = 0U; index < second.size(); ++index) {
    second[index] = allocate(size);
    EXPECT_EQ(second[index], first[index]);
  }
  for (auto iterator = second.rbegin(); iterator != second.rend(); ++iterator) {
    EXPECT_EQ(
        nalloc_allocation_deallocate(&runtime_, &thread_, *iterator).outcome,
        NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform, MediumPolicyKeepsUsingTheSharedContainer) {
  require_runtime();
  constexpr std::size_t allocation_count = 17U;
  const std::size_t size = layout_.page_size * 32U;
  std::array<std::uintptr_t, allocation_count> addresses{};
  addresses[0] = allocate(size);

  const nalloc_page_id first_container =
      nalloc_slab_ref_page(thread_.page_slots.container);
  const nalloc_slab_head *const first_head = nalloc_slab_head_record(
      &layout_, nalloc_page_id_make(first_container.value + 1U));
  EXPECT_EQ(first_head->slot_count,
            NALLOC_PAGE_SLOT_MEDIUM_CONTAINER_BYTES / layout_.page_size);
  nalloc_extent_head_record *first_marker = nullptr;
  ASSERT_TRUE(
      nalloc_extent_plane_resolve(&layout_, first_container, &first_marker));
  nalloc_extent_head_snapshot first_snapshot{};
  ASSERT_TRUE(nalloc_extent_head_snapshot_read(first_marker, &first_snapshot));
  nalloc_extent_head_owned_fields first_fields{};
  ASSERT_TRUE(nalloc_extent_head_owned_fields_read(first_marker, first_snapshot,
                                                   &first_fields));
  EXPECT_EQ(first_fields.flags & NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED, 0U);

  for (std::size_t index = 1U; index < addresses.size(); ++index) {
    addresses[index] = allocate(size);
  }

  const nalloc_page_id container =
      nalloc_slab_ref_page(thread_.page_slots.container);
  EXPECT_EQ(container.value, first_container.value);
  const nalloc_slab_head *const head = nalloc_slab_head_record(
      &layout_, nalloc_page_id_make(container.value + 1U));
  EXPECT_EQ(head->slot_count,
            NALLOC_PAGE_SLOT_MEDIUM_CONTAINER_BYTES / layout_.page_size);
  EXPECT_EQ(first_fields.flags & NALLOC_EXTENT_HEAD_FLAG_HUGE_PREFERRED, 0U);

  for (const std::uintptr_t address : addresses) {
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
        NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform,
       SustainedSmallGrowthUsesOneSharedContainerWithoutOrdinaryChunks) {
  require_runtime();
  constexpr std::size_t allocation_count = 65U;
  constexpr std::size_t size = NALLOC_SIZE_CLASS_SMALL_LIMIT;
  std::array<std::uintptr_t, allocation_count> addresses{};
  for (std::uintptr_t &address : addresses) {
    address = allocate(size);
  }

  EXPECT_EQ(thread_.domain.arena.chunk_count, 0U);
  const nalloc_page_id container =
      nalloc_slab_ref_page(thread_.page_slots.container);
  for (const std::uintptr_t address : addresses) {
    const nalloc_page_id page =
        nalloc_geometry_page_id(&layout_.geometry, address);
    EXPECT_GE(page.value, container.value);
    EXPECT_LT(page.value, container.value + NALLOC_PAGE_CONTAINER_PAGES);
  }

  for (const std::uintptr_t address : addresses) {
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
        NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform,
       RepeatedMediumSmallPhasesStayAtPinnedPlusLiveHighWaterMark) {
  require_runtime();
  std::array<std::uint32_t, 8U> containers{};
  std::size_t container_count = 0U;
  std::vector<std::uintptr_t> objects;
  objects.reserve(512U);
  const std::uintptr_t pinned = allocate(64U);
  containers[container_count++] = container_of(pinned);
  for (std::size_t round = 0U; round < 128U; ++round) {
    for (const std::size_t size : {std::size_t{131072U}, std::size_t{32768U}}) {
      for (std::size_t index = 0U; index < 512U; ++index) {
        const std::uintptr_t object = allocate(size);
        objects.push_back(object);
        const std::uint32_t container = container_of(object);
        std::size_t known = 0U;
        while (known < container_count && containers[known] != container) {
          ++known;
        }
        if (known == container_count) {
          ASSERT_LT(container_count, containers.size());
          containers[container_count++] = container;
        }
      }
      for (const std::uintptr_t object : objects) {
        ASSERT_EQ(nalloc_allocation_try_deallocate(&runtime_, &thread_, object)
                      .outcome,
                  NALLOC_DISPATCH_OK);
      }
      objects.clear();
    }
  }
  EXPECT_LE(container_count, 5U);
  std::size_t owned_count =
      nalloc_slab_ref_is_exhausted(thread_.page_slots.container) ? 0U : 1U;
  nalloc_slab_ref reference = thread_.page_slots.reuse_head;
  while (!nalloc_slab_ref_is_exhausted(reference)) {
    ASSERT_LT(owned_count, 8U);
    ++owned_count;
    const nalloc_page_id container = nalloc_slab_ref_page(reference);
    const std::uintptr_t policy_address =
        layout_.bases[NALLOC_GEOMETRY_REGION_LOCAL] +
        static_cast<std::uintptr_t>(container.value + 2U) *
            NALLOC_GEOMETRY_LOCAL_RECORD_BYTES;
    // Test follows the owner-only candidate link in external metadata.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const auto *const policy =
        reinterpret_cast<const nalloc_page_container_policy *>(policy_address);
    // NOLINTEND(performance-no-int-to-ptr)
    reference = policy->next_reuse;
  }
  EXPECT_LE(owned_count, 5U);
  nalloc_allocation_extent_statistics statistics{};
  ASSERT_TRUE(
      nalloc_allocation_try_extent_statistics_snapshot(&runtime_, &statistics));
  EXPECT_LE(statistics.committed_payload_pages,
            5U * NALLOC_PAGE_CONTAINER_PAGES);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, pinned).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       FirstVariableContainerReclaimsCompletelyEmptySmallArena) {
  require_runtime();
  constexpr std::size_t small_size = 32768U;
  constexpr std::size_t allocation_count = 64U;
  std::array<std::uintptr_t, allocation_count> small{};
  for (std::uintptr_t &address : small) {
    address = allocate(small_size);
    fill(address, 1U, UINT8_C(0x5a));
  }

  for (const std::uintptr_t address : small) {
    ASSERT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
        NALLOC_DISPATCH_OK);
  }
  ASSERT_EQ(nalloc_thread_retire_empty(&small_, &thread_).outcome,
            NALLOC_SMALL_OK);

  const std::uintptr_t medium =
      allocate(static_cast<std::size_t>(128U) * 1024U);
  EXPECT_EQ(kind_of(small.front()), NALLOC_PAGE_KIND_RETAINED);

  nalloc_allocation_owner_statistics owner{};
  ASSERT_TRUE(nalloc_allocation_try_owner_statistics_snapshot(
      &runtime_, &thread_.domain, &owner));
  EXPECT_EQ(owner.ordinary_retained_pages, 0U);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, medium).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       FirstVariableContainerPreservesSmallArenaWithOneLiveObject) {
  require_runtime();
  constexpr std::size_t small_size = 32768U;
  constexpr std::size_t allocation_count = 65U;
  std::array<std::uintptr_t, allocation_count> small{};
  for (std::uintptr_t &address : small) {
    address = allocate(small_size);
    fill(address, 1U, UINT8_C(0x5a));
  }
  for (std::size_t index = 0U; index + 1U < small.size(); ++index) {
    ASSERT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, small[index])
            .outcome,
        NALLOC_DISPATCH_OK);
  }
  ASSERT_EQ(nalloc_thread_retire_empty(&small_, &thread_).outcome,
            NALLOC_SMALL_OK);

  const std::uintptr_t medium =
      allocate(static_cast<std::size_t>(128U) * 1024U);
  EXPECT_EQ(kind_of(small.front()), NALLOC_PAGE_KIND_RETAINED);
  EXPECT_EQ(kind_of(small.back()), NALLOC_PAGE_KIND_SLAB);
  expect_bytes(small.back(), 1U, UINT8_C(0x5a));
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, medium).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_allocation_try_deallocate(&runtime_, &thread_, small.back())
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       MediumPolicyExhaustionDrainsSharedRemoteWordWithoutPayloadAccess) {
  require_runtime(true);
  const std::size_t size = layout_.page_size * 9U - 1U;
  std::array<std::uintptr_t, NALLOC_SLAB_MAX_SLOTS> slots{};
  slots[0] = allocate(size);
  const nalloc_page_id anchor =
      nalloc_slab_ref_page(thread_.page_slots.container);
  const nalloc_page_id control = nalloc_page_id_make(anchor.value + 1U);
  const nalloc_slab_head *const head =
      nalloc_slab_head_record(&layout_, control);
  ASSERT_EQ(head->slot_count,
            NALLOC_PAGE_SLOT_MEDIUM_CONTAINER_BYTES / layout_.page_size);
  const std::uint16_t allocation_count =
      static_cast<std::uint16_t>(NALLOC_PAGE_CONTAINER_PAGES / 9U);
  for (std::uint16_t slot = 1U; slot < allocation_count; ++slot) {
    slots[slot] = allocate(size);
  }

  ASSERT_EQ(nalloc_vm_protect(backend_, slots[0], layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &peer_, slots[0]).outcome,
      NALLOC_DISPATCH_OK);
  const std::uintptr_t reclaimed = allocate(size);
  EXPECT_EQ(reclaimed, slots[0]);
  EXPECT_EQ(kind_of(slots[0]), NALLOC_PAGE_KIND_SLOT_RANGE);
  ASSERT_EQ(nalloc_vm_protect(backend_, slots[0], layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);

  for (std::uint16_t slot = 1U; slot < allocation_count; ++slot) {
    EXPECT_EQ(nalloc_allocation_try_deallocate(&runtime_, &thread_, slots[slot])
                  .outcome,
              NALLOC_DISPATCH_OK);
  }
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, reclaimed).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       MediumPolicyCloseRetiresOnlyAfterTheLastSlotReturns) {
  require_runtime();
  const std::size_t size = layout_.page_size * 9U - 1U;
  const std::uintptr_t address = allocate(size);
  EXPECT_EQ(nalloc_thread_close(&small_, &thread_).outcome,
            NALLOC_SMALL_NOT_EMPTY);
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread_.page_slots.container));
  ASSERT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
      NALLOC_DISPATCH_OK);
  ASSERT_EQ(nalloc_thread_close(&small_, &thread_).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(kind_of(address), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       AbandonedMediumPolicySlotIsReapedAfterRemoteReturn) {
  require_runtime(true);
  const std::uintptr_t address = allocate(layout_.page_size * 9U - 1U);
  ASSERT_EQ(nalloc_thread_abandon(&small_, &thread_).outcome, NALLOC_SMALL_OK);
  ASSERT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &peer_, address).outcome,
      NALLOC_DISPATCH_OK);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&small_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  EXPECT_EQ(kind_of(address), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       LargePolicyConsumesDifferentPageSlotsFromOneContainer) {
  require_runtime();
  const std::size_t first_size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::size_t second_size = first_size + layout_.page_size * 7U;
  const std::uintptr_t first = allocate(first_size);
  const nalloc_slab_ref reference = thread_.page_slots.container;
  ASSERT_FALSE(nalloc_slab_ref_is_exhausted(reference));
  ASSERT_EQ(kind_of(first), NALLOC_PAGE_KIND_SLOT_RANGE);

  const std::uintptr_t second = allocate(second_size);
  EXPECT_NE(second, first);
  const std::size_t first_pages =
      (first_size + layout_.page_size - 1U) / layout_.page_size;
  const std::uint32_t second_pages = static_cast<std::uint32_t>(
      (second_size + layout_.page_size - 1U) / layout_.page_size);
  static_cast<void>(first_pages);
  EXPECT_NE(second, first);
  EXPECT_EQ(thread_.page_slots.container.value, reference.value);
  EXPECT_EQ(kind_of(second), NALLOC_PAGE_KIND_SLOT_RANGE);

  const nalloc_slab_cursor before_return = thread_.page_slots.cursor;
  ASSERT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, second).outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(thread_.page_slots.cursor.next_slot.value,
            before_return.next_slot.value + second_pages);
  EXPECT_EQ(thread_.page_slots.cursor.available_slots,
            before_return.available_slots + second_pages);
  EXPECT_EQ(kind_of(second), NALLOC_PAGE_KIND_RETAINED);

  const std::uintptr_t reused = allocate(second_size);
  EXPECT_EQ(reused, second);
  ASSERT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, reused).outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, first).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       PageSlotExhaustionDrainsRemoteWithoutPayloadAccess) {
  require_runtime(true);
  const std::size_t size = layout_.page_size * NALLOC_CHUNK_PAGES;
  constexpr std::size_t slot_count = 8U;
  std::array<std::uintptr_t, slot_count> slots{};
  for (std::uintptr_t &slot : slots) {
    slot = allocate(size);
  }
  const nalloc_slab_ref reference = thread_.page_slots.container;
  ASSERT_FALSE(nalloc_slab_ref_is_exhausted(reference));
  EXPECT_EQ(thread_.page_slots.cursor.available_slots, 0U);
  ASSERT_EQ(nalloc_vm_protect(backend_, slots[0], size, NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  for (const std::uintptr_t slot : slots) {
    ASSERT_EQ(nalloc_allocation_try_deallocate(&runtime_, &peer_, slot).outcome,
              NALLOC_DISPATCH_OK);
  }
  EXPECT_EQ(allocate(size), slots[0]);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, slots[0], size, NALLOC_VM_ACCESS_READ_WRITE),
      NALLOC_VM_OK);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, slots[0]).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, PageSlotNonLifoReturnDoesNotRewindCursor) {
  require_runtime();
  const std::size_t size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::uintptr_t first = allocate(size);
  const std::uintptr_t second = allocate(size);
  const nalloc_slab_cursor before_return = thread_.page_slots.cursor;

  ASSERT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, first).outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(thread_.page_slots.cursor.next_slot.value,
            before_return.next_slot.value);
  EXPECT_EQ(thread_.page_slots.cursor.available_slots,
            before_return.available_slots);
  EXPECT_EQ(kind_of(first), NALLOC_PAGE_KIND_SLOT_RANGE);

  ASSERT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, second).outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(kind_of(second), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       PageSlotConsumesCursorTailBeforeInspectingReturnedStarts) {
  require_runtime(true);
  const std::size_t size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  constexpr std::size_t allocation_count = 16U;
  std::array<std::uintptr_t, allocation_count> first{};
  std::array<std::uintptr_t, allocation_count> continued{};
  for (std::uintptr_t &address : first) {
    address = allocate(size);
  }
  nalloc_allocation_extent_statistics first_live{};
  ASSERT_TRUE(
      nalloc_allocation_try_extent_statistics_snapshot(&runtime_, &first_live));
  const std::size_t page_count =
      (size + layout_.page_size - 1U) / layout_.page_size;
  const std::size_t tail_allocations =
      thread_.page_slots.cursor.available_slots / page_count;
  ASSERT_LT(tail_allocations, continued.size());
  for (const std::uintptr_t address : first) {
    ASSERT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &peer_, address).outcome,
        NALLOC_DISPATCH_OK);
  }
  for (std::uintptr_t &address : continued) {
    address = allocate(size);
  }
  nalloc_allocation_extent_statistics second_live{};
  ASSERT_TRUE(nalloc_allocation_try_extent_statistics_snapshot(&runtime_,
                                                               &second_live));
  EXPECT_EQ(second_live.available_extents, first_live.available_extents);
  for (std::size_t index = 0U; index < continued.size(); ++index) {
    const std::uintptr_t address = continued[index];
    bool was_reused = false;
    for (const std::uintptr_t prior : first) {
      was_reused = was_reused || address == prior;
    }
    EXPECT_EQ(was_reused, index >= tail_allocations);
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
        NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform,
       AbandonedPageSlotContainerIsReapedAfterRemoteReturn) {
  require_runtime(true);
  const std::size_t size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::uintptr_t address = allocate(size);
  ASSERT_EQ(nalloc_thread_abandon(&small_, &thread_).outcome, NALLOC_SMALL_OK);
  ASSERT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &peer_, address).outcome,
      NALLOC_DISPATCH_OK);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&small_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  EXPECT_EQ(kind_of(address), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(AllocationRuntimePlatform,
       StatisticsDeriveMixedLiveReturnedAndRetainedStateWithoutPayloadAccess) {
  require_runtime(true);
  const std::size_t small_size = 64U;
  const std::size_t medium_size = layout_.page_size * 9U - 1U;
  const std::size_t large_size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  const std::uintptr_t small_live = allocate(small_size);
  const std::uintptr_t small_returned = allocate(small_size);
  const std::uintptr_t medium = allocate(medium_size);
  const std::uintptr_t large_address = allocate(large_size);
  ASSERT_EQ(nalloc_allocation_try_deallocate(&runtime_, &peer_, small_returned)
                .outcome,
            NALLOC_DISPATCH_OK);

  const nalloc_class_id small_class = nalloc_size_class_map_small(small_size);
  const nalloc_size_class_record *const small_record =
      nalloc_size_class_record_for(small_class);
  const nalloc_page_id small_page =
      nalloc_geometry_page_id(&layout_.geometry, small_live);
  const std::uintptr_t small_descriptor_address =
      nalloc_geometry_descriptor(&layout_.geometry, small_page);
  // Test deliberately inspects separately mapped descriptor metadata.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor small_descriptor =
      *reinterpret_cast<const nalloc_page_descriptor *>(
          small_descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_page_id small_anchor = nalloc_geometry_page_id_in_same_chunk(
      small_page, nalloc_page_descriptor_slab_anchor(small_descriptor));
  const std::uintptr_t small_payload =
      nalloc_geometry_page_address(&layout_.geometry, small_anchor);
  const std::size_t small_span = nalloc_size_class_slab_bytes(small_record);
  std::size_t large_usable = 0U;
  ASSERT_TRUE(nalloc_allocation_try_usable_size(&runtime_, large_address,
                                                &large_usable));
  ASSERT_EQ(nalloc_vm_protect(backend_, small_payload, small_span,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, medium, layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, large_address, large_usable,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  nalloc_allocation_owner_statistics owner{};
  ASSERT_TRUE(nalloc_allocation_try_owner_statistics_snapshot(
      &runtime_, &thread_.domain, &owner));
  EXPECT_EQ(owner.chunk_count, 0U);
  EXPECT_EQ(owner.small_slab_count, 0U);
  EXPECT_EQ(owner.small_live_objects, 0U);
  EXPECT_EQ(owner.small_remote_pending_objects, 0U);
  EXPECT_EQ(owner.small_live_usable_bytes, 0U);
  EXPECT_EQ(owner.described_payload_pages, 0U);
  EXPECT_EQ(owner.committed_payload_pages, owner.described_payload_pages);
  EXPECT_EQ(owner.ordinary_available_pages,
            owner.chunk_count * NALLOC_CHUNK_PAGES -
                owner.described_payload_pages);
  EXPECT_EQ(owner.ordinary_retained_pages, 0U);
  EXPECT_EQ(owner.ordinary_quarantined_pages, 0U);
  EXPECT_EQ(owner.ordinary_unresolved_pages, 0U);

  nalloc_allocation_extent_statistics page_slots_statistics{};
  ASSERT_TRUE(nalloc_allocation_try_extent_statistics_snapshot(
      &runtime_, &page_slots_statistics));
  EXPECT_EQ(page_slots_statistics.live_extents, 2U);
  EXPECT_EQ(page_slots_statistics.live_requested_bytes,
            medium_size + large_size);
  EXPECT_EQ(page_slots_statistics.live_usable_bytes,
            layout_.page_size * 9U + large_usable);
  const nalloc_slab_ref page_slots_reference = thread_.page_slots.container;
  ASSERT_FALSE(nalloc_slab_ref_is_exhausted(page_slots_reference));
  EXPECT_EQ(page_slots_statistics.described_payload_pages,
            small_record->slab_pages + 9U + large_usable / layout_.page_size);
  EXPECT_EQ(page_slots_statistics.committed_payload_pages,
            NALLOC_PAGE_CONTAINER_PAGES);
  EXPECT_EQ(
      page_slots_statistics.retained_payload_pages,
      page_slots_statistics.committed_payload_pages -
          (small_record->slab_pages + 9U + large_usable / layout_.page_size));
  EXPECT_EQ(page_slots_statistics.available_extents + 1U,
            page_slots_statistics.extent_capacity);

  ASSERT_EQ(nalloc_allocation_try_deallocate(&runtime_, &peer_, medium).outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_TRUE(nalloc_allocation_try_extent_statistics_snapshot(
      &runtime_, &page_slots_statistics));
  EXPECT_EQ(page_slots_statistics.live_extents, 1U);
  EXPECT_EQ(page_slots_statistics.live_requested_bytes, large_size);
  EXPECT_EQ(page_slots_statistics.live_usable_bytes, large_usable);

  ASSERT_EQ(nalloc_vm_protect(backend_, small_payload, small_span,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, medium, layout_.page_size * 9U,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, large_address, large_usable,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, small_live).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_allocation_try_deallocate(&runtime_, &thread_, large_address)
                .outcome,
            NALLOC_DISPATCH_OK);

  ASSERT_TRUE(nalloc_allocation_try_extent_statistics_snapshot(
      &runtime_, &page_slots_statistics));
  EXPECT_EQ(page_slots_statistics.live_extents, 0U);
  EXPECT_EQ(page_slots_statistics.retained_extents, 0U);
  EXPECT_EQ(page_slots_statistics.retained_payload_pages,
            NALLOC_PAGE_CONTAINER_PAGES - small_record->slab_pages);
  EXPECT_EQ(page_slots_statistics.committed_payload_pages,
            NALLOC_PAGE_CONTAINER_PAGES);
  EXPECT_EQ(page_slots_statistics.available_extents + 1U,
            page_slots_statistics.extent_capacity);
}

TEST_F(AllocationRuntimePlatform,
       VariableSlotStatisticsCoverMultipleMediumContainers) {
  require_runtime();
  constexpr std::size_t run_count =
      static_cast<std::size_t>(NALLOC_PAGE_ARENA_CHUNK_CAPACITY) * 2U;
  const std::size_t run_bytes = layout_.page_size * 256U;
  std::array<std::uintptr_t, run_count> runs{};
  for (std::uintptr_t &run : runs) {
    run = allocate(run_bytes);
    ASSERT_EQ(
        nalloc_vm_protect(backend_, run, run_bytes, NALLOC_VM_ACCESS_NONE),
        NALLOC_VM_OK);
  }

  nalloc_allocation_extent_statistics statistics{};
  ASSERT_TRUE(
      nalloc_allocation_try_extent_statistics_snapshot(&runtime_, &statistics));
  EXPECT_EQ(statistics.live_extents, run_count);
  EXPECT_EQ(statistics.live_requested_bytes, run_count * run_bytes);
  EXPECT_EQ(statistics.live_usable_bytes, run_count * run_bytes);
  EXPECT_EQ(statistics.described_payload_pages,
            run_count * run_bytes / layout_.page_size);
  EXPECT_EQ(statistics.committed_payload_pages,
            statistics.described_payload_pages);

  for (const std::uintptr_t run : runs) {
    ASSERT_EQ(nalloc_vm_protect(backend_, run, run_bytes,
                                NALLOC_VM_ACCESS_READ_WRITE),
              NALLOC_VM_OK);
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, run).outcome,
        NALLOC_DISPATCH_OK);
  }
}

TEST_F(AllocationRuntimePlatform, NormalizesZeroAndHonorsSmallAlignment) {
  require_runtime();
  const std::uintptr_t zero = allocate(0U);
  const std::uintptr_t aligned = allocate(65U, 64U);
  const std::uintptr_t over_aligned = allocate(65U, 8192U);
  EXPECT_EQ(zero % NALLOC_SIZE_CLASS_MIN_ALIGNMENT, 0U);
  EXPECT_EQ(aligned % 64U, 0U);
  EXPECT_EQ(over_aligned % 8192U, 0U);
  EXPECT_EQ(kind_of(over_aligned), NALLOC_PAGE_KIND_SLOT_RANGE);
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, zero).outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, aligned).outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate(&runtime_, &thread_, over_aligned).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, 0U).outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       AlignedAllocEnforcesSizeMultipleAcrossEveryRegime) {
  require_runtime();
  struct AlignedCase {
    std::size_t alignment;
    std::size_t size;
    nalloc_page_kind kind;
  };
  const std::array<AlignedCase, 5U> cases{{
      {1U, 65U, NALLOC_PAGE_KIND_SLAB},
      {64U, 128U, NALLOC_PAGE_KIND_SLAB},
      {4096U, 4096U, NALLOC_PAGE_KIND_SLAB},
      {4096U, 36864U, NALLOC_PAGE_KIND_SLOT_RANGE},
      {8192U, 8192U, NALLOC_PAGE_KIND_SLOT_RANGE},
  }};
  for (const AlignedCase request : cases) {
    std::uintptr_t address = 0U;
    ASSERT_EQ(nalloc_allocation_try_aligned_alloc(&runtime_, &thread_,
                                                  request.alignment,
                                                  request.size, &address)
                  .outcome,
              NALLOC_DISPATCH_OK);
    EXPECT_EQ(address % request.alignment, 0U);
    EXPECT_EQ(kind_of(address), request.kind);
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
        NALLOC_DISPATCH_OK);
  }

  std::uintptr_t zero = 0U;
  ASSERT_EQ(nalloc_allocation_aligned_alloc(&runtime_, &thread_, 64U, 0U, &zero)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(zero % 64U, 0U);
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, zero).outcome,
            NALLOC_DISPATCH_OK);

  std::uintptr_t ceiling = 0U;
  ASSERT_EQ(nalloc_allocation_try_aligned_alloc(
                &runtime_, &thread_, NALLOC_EXTENT_MAX_BYTES, 0U, &ceiling)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(ceiling % NALLOC_EXTENT_MAX_BYTES, 0U);
  EXPECT_EQ(kind_of(ceiling), NALLOC_PAGE_KIND_SLOT_RANGE);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, ceiling).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       PosixMemalignAcceptsNonmultipleSizesAcrossEveryRegime) {
  require_runtime();
  struct AlignedCase {
    std::size_t alignment;
    std::size_t size;
    nalloc_page_kind kind;
  };
  const std::array<AlignedCase, 4U> cases{{
      {sizeof(void *), 1U, NALLOC_PAGE_KIND_SLAB},
      {64U, 65U, NALLOC_PAGE_KIND_SLAB},
      {4096U, 32769U, NALLOC_PAGE_KIND_SLOT_RANGE},
      {8192U, 65U, NALLOC_PAGE_KIND_SLOT_RANGE},
  }};
  for (const AlignedCase request : cases) {
    std::uintptr_t address = 0U;
    ASSERT_EQ(nalloc_allocation_try_posix_memalign(&runtime_, &thread_,
                                                   request.alignment,
                                                   request.size, &address)
                  .outcome,
              NALLOC_DISPATCH_OK);
    EXPECT_EQ(address % request.alignment, 0U);
    EXPECT_EQ(kind_of(address), request.kind);
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
        NALLOC_DISPATCH_OK);
  }

  std::uintptr_t zero = 0U;
  ASSERT_EQ(nalloc_allocation_posix_memalign(&runtime_, &thread_,
                                             sizeof(void *), 0U, &zero)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(zero % sizeof(void *), 0U);
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, zero).outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       AlignedApisRejectMalformedAndUnsupportedRequestsWithoutOutput) {
  require_runtime();
  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_try_aligned_alloc(&runtime_, &thread_, 0U, 0U,
                                                &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_try_aligned_alloc(&runtime_, &thread_, 3U, 6U,
                                                &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_try_aligned_alloc(&runtime_, &thread_, 64U, 65U,
                                                &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_try_aligned_alloc(nullptr, &thread_, 64U, 64U,
                                                &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  const std::size_t insufficient_alignment = sizeof(void *) / 2U;
  ASSERT_NE(insufficient_alignment, 0U);
  EXPECT_EQ(nalloc_allocation_try_posix_memalign(
                &runtime_, &thread_, insufficient_alignment, 1U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_try_posix_memalign(
                &runtime_, &thread_, sizeof(void *) * 3U, 1U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  EXPECT_EQ(nalloc_allocation_try_aligned_alloc(
                &runtime_, &thread_, 16U,
                (std::size_t{NALLOC_EXTENT_MAX_BYTES} + 16U), &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(nalloc_allocation_try_posix_memalign(
                &runtime_, &thread_, sizeof(void *),
                std::size_t{NALLOC_EXTENT_MAX_BYTES} + 1U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
}

TEST_F(AllocationRuntimePlatform, RejectsMalformedAndInteriorPointers) {
  require_runtime();
  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_try_calloc(nullptr, &thread_, 1U, 64U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(
      nalloc_allocation_try_reallocate(nullptr, &thread_, 0U, 64U, &unchanged)
          .outcome,
      NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(
      nalloc_allocation_try_allocate(&runtime_, &thread_, 64U, 24U, &unchanged)
          .outcome,
      NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_try_allocate(&runtime_, &thread_,
                                           NALLOC_EXTENT_MAX_BYTES + 1U, 16U,
                                           &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  const std::uintptr_t address = allocate(64U);
  std::size_t usable = 77U;
  EXPECT_FALSE(
      nalloc_allocation_try_usable_size(&runtime_, address + 1U, &usable));
  EXPECT_EQ(usable, 77U);
  EXPECT_EQ(nalloc_allocation_try_deallocate(&runtime_, &thread_, address + 1U)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_try_reallocate(&runtime_, &thread_, address + 1U,
                                             128U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, address).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, RoutesCrossThreadFreesWithoutPayloadAccess) {
  require_runtime(true);
  const std::uintptr_t small = allocate(64U);
  const std::uintptr_t medium = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U);
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &peer_, small).outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_allocation_try_deallocate(&runtime_, &peer_, medium).outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       DerivedPageDeallocationRoutesEveryRegimeWithoutPayloadAccess) {
  require_runtime();
  const std::array<std::size_t, 3U> requests{
      64U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U,
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U};
  for (const std::size_t request : requests) {
    const std::uintptr_t address = allocate(request);
    nalloc_page_id page = nalloc_page_id_invalid();
    ASSERT_TRUE(nalloc_geometry_try_page_id(&layout_.geometry, address, &page));
    std::size_t protected_bytes = 0U;
    if (request > nalloc_allocation_policy_medium_limit(runtime_.policy)) {
      ASSERT_TRUE(nalloc_allocation_try_usable_size(&runtime_, address,
                                                    &protected_bytes));
      ASSERT_EQ(nalloc_vm_protect(backend_, address, protected_bytes,
                                  NALLOC_VM_ACCESS_NONE),
                NALLOC_VM_OK);
    }
    EXPECT_EQ(
        nalloc_allocation_deallocate_page(&runtime_, &thread_, address, page)
            .outcome,
        NALLOC_DISPATCH_OK);
    if (protected_bytes != 0U) {
      ASSERT_EQ(nalloc_vm_protect(backend_, address, protected_bytes,
                                  NALLOC_VM_ACCESS_READ_WRITE),
                NALLOC_VM_OK);
    }
  }
}

TEST_F(AllocationRuntimePlatform, CallocChecksOverflowAndZeroesEveryRegime) {
  require_runtime();
  const std::array<std::size_t, 3U> requests{
      64U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U,
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U};
  for (const std::size_t request : requests) {
    std::uintptr_t first = 0U;
    ASSERT_EQ(
        nalloc_allocation_try_calloc(&runtime_, &thread_, 1U, request, &first)
            .outcome,
        NALLOC_DISPATCH_OK);
    expect_bytes(first, request, 0U);
    fill(first, request, UINT8_C(0xa5));
    ASSERT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, first).outcome,
        NALLOC_DISPATCH_OK);

    std::uintptr_t reused = 0U;
    ASSERT_EQ(
        nalloc_allocation_try_calloc(&runtime_, &thread_, request, 1U, &reused)
            .outcome,
        NALLOC_DISPATCH_OK);
    expect_bytes(reused, request, 0U);
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, reused).outcome,
        NALLOC_DISPATCH_OK);
  }

  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_try_calloc(
                &runtime_, &thread_, std::numeric_limits<std::size_t>::max(),
                2U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_try_calloc(&runtime_, &thread_, 1U,
                                         NALLOC_EXTENT_MAX_BYTES + 1U,
                                         &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  std::uintptr_t zero = 0U;
  ASSERT_EQ(
      nalloc_allocation_try_calloc(&runtime_, &thread_, 0U, 99U, &zero).outcome,
      NALLOC_DISPATCH_OK);
  expect_bytes(zero, 1U, 0U);
  EXPECT_EQ(nalloc_allocation_try_deallocate(&runtime_, &thread_, zero).outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, ReallocMovesAcrossRegimesAndPreservesData) {
  require_runtime();
  std::uintptr_t current = allocate(64U);
  fill(current, 64U, UINT8_C(0x5a));

  std::uintptr_t moved = 0U;
  const std::size_t medium_size = NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U;
  ASSERT_EQ(nalloc_allocation_try_reallocate(&runtime_, &thread_, current,
                                             medium_size, &moved)
                .outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_NE(moved, current);
  EXPECT_EQ(kind_of(moved), NALLOC_PAGE_KIND_SLOT_RANGE);
  expect_bytes(moved, 64U, UINT8_C(0x5a));
  fill(moved, 256U, UINT8_C(0x3c));

  current = moved;
  const std::size_t large_size =
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U;
  ASSERT_EQ(nalloc_allocation_try_reallocate(&runtime_, &thread_, current,
                                             large_size, &moved)
                .outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_NE(moved, current);
  EXPECT_EQ(kind_of(moved), NALLOC_PAGE_KIND_SLOT_RANGE);
  expect_bytes(moved, 256U, UINT8_C(0x3c));
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, moved).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       ReallocKeepsMediumSlotsCapacityAndMovesOnlyOnGrowth) {
  require_runtime();
  const std::size_t initial_size = layout_.page_size * 9U - 1U;
  const std::uintptr_t original = allocate(initial_size);
  ASSERT_EQ(kind_of(original), NALLOC_PAGE_KIND_SLOT_RANGE);
  fill(original, initial_size, UINT8_C(0x4d));

  std::uintptr_t resized = 0U;
  ASSERT_EQ(nalloc_allocation_try_reallocate(&runtime_, &thread_, original,
                                             layout_.page_size * 4U - 1U,
                                             &resized)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(resized, original);
  expect_bytes(resized, initial_size, UINT8_C(0x4d));

  std::uintptr_t moved = 0U;
  ASSERT_EQ(nalloc_allocation_try_reallocate(&runtime_, &thread_, resized,
                                             layout_.page_size * 20U - 1U,
                                             &moved)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_NE(moved, original);
  expect_bytes(moved, initial_size, UINT8_C(0x4d));
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, moved).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, ReallocReusesCapacityAndImplementsZeroSize) {
  require_runtime();
  const std::array<std::size_t, 3U> requests{
      65U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U,
      nalloc_allocation_policy_medium_limit(runtime_.policy) + 1U};
  for (const std::size_t request : requests) {
    const std::uintptr_t original = allocate(request);
    fill(original, request, UINT8_C(0x69));
    std::size_t usable = 0U;
    ASSERT_TRUE(
        nalloc_allocation_try_usable_size(&runtime_, original, &usable));
    ASSERT_GE(usable, request);
    std::uintptr_t resized = 0U;
    ASSERT_EQ(nalloc_allocation_try_reallocate(&runtime_, &thread_, original,
                                               usable, &resized)
                  .outcome,
              NALLOC_DISPATCH_OK);
    EXPECT_EQ(resized, original);
    expect_bytes(resized, request, UINT8_C(0x69));
    EXPECT_EQ(
        nalloc_allocation_try_deallocate(&runtime_, &thread_, resized).outcome,
        NALLOC_DISPATCH_OK);
  }

  std::uintptr_t from_null = 0U;
  ASSERT_EQ(
      nalloc_allocation_try_reallocate(&runtime_, &thread_, 0U, 64U, &from_null)
          .outcome,
      NALLOC_DISPATCH_OK);
  std::uintptr_t released = std::uintptr_t{0x1234};
  ASSERT_EQ(nalloc_allocation_try_reallocate(&runtime_, &thread_, from_null, 0U,
                                             &released)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(released, 0U);
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, from_null).outcome,
      NALLOC_DISPATCH_INVALID);
}

TEST_F(AllocationRuntimePlatform, ReallocFailurePreservesOldObjectAndOutput) {
  require_runtime();
  const std::uintptr_t original = allocate(64U);
  fill(original, 64U, UINT8_C(0xc3));
  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_try_reallocate(&runtime_, &thread_, original,
                                             NALLOC_EXTENT_MAX_BYTES + 1U,
                                             &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  expect_bytes(original, 64U, UINT8_C(0xc3));
  EXPECT_EQ(
      nalloc_allocation_try_deallocate(&runtime_, &thread_, original).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform,
       TrustedCallocAndReallocHonorRegisteredThreadContract) {
  require_runtime();
  std::uintptr_t original = 0U;
  ASSERT_EQ(
      nalloc_allocation_calloc(&runtime_, &thread_, 4U, 16U, &original).outcome,
      NALLOC_DISPATCH_OK);
  expect_bytes(original, 64U, 0U);
  fill(original, 64U, UINT8_C(0x7d));

  std::uintptr_t moved = 0U;
  ASSERT_EQ(nalloc_allocation_reallocate(&runtime_, &thread_, original,
                                         NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U,
                                         &moved)
                .outcome,
            NALLOC_DISPATCH_OK);
  ASSERT_NE(moved, original);
  EXPECT_EQ(kind_of(moved), NALLOC_PAGE_KIND_SLOT_RANGE);
  expect_bytes(moved, 64U, UINT8_C(0x7d));

  std::size_t usable = 0U;
  ASSERT_TRUE(nalloc_allocation_try_usable_size(&runtime_, moved, &usable));
  std::uintptr_t same = 0U;
  ASSERT_EQ(
      nalloc_allocation_reallocate(&runtime_, &thread_, moved, usable, &same)
          .outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(same, moved);
  expect_bytes(same, 64U, UINT8_C(0x7d));

  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_calloc(&runtime_, &thread_,
                                     std::numeric_limits<std::size_t>::max(),
                                     2U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_deallocate(&runtime_, &thread_, same).outcome,
            NALLOC_DISPATCH_OK);
}

} // namespace
