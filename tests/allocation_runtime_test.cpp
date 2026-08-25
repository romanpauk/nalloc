#include <array>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/allocation_runtime.h"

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
        nalloc_large_pool_bootstrap(backend_, &layout_, &large_pool_).outcome !=
            NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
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
    small_ = {&layout_, &pool_, backend_, density_.data(), 2U, 0U};
    medium_ = {&layout_, &pool_, backend_, 2U, 0U};
    large_ = {&layout_, &large_pool_, backend_};
    runtime_ = {&small_, &medium_, &large_, nalloc_allocation_policy_default()};
    ready_ = nalloc_small_thread_initialize(&thread_) &&
             nalloc_small_thread_initialize(&peer_) &&
             nalloc_allocation_runtime_is_canonical(&runtime_);
  }

  void TearDown() override {
    if (peer_.state == NALLOC_SMALL_THREAD_REGISTERED) {
      static_cast<void>(nalloc_medium_drain_returned(&medium_, &peer_.domain));
      EXPECT_EQ(nalloc_small_thread_close(&small_, &peer_).outcome,
                NALLOC_SMALL_OK);
    }
    if (thread_.state == NALLOC_SMALL_THREAD_REGISTERED) {
      static_cast<void>(
          nalloc_medium_drain_returned(&medium_, &thread_.domain));
      EXPECT_EQ(nalloc_small_thread_close(&small_, &thread_).outcome,
                NALLOC_SMALL_OK);
    }
    if (nalloc_large_pool_has_reservation(&large_pool_)) {
      EXPECT_EQ(nalloc_large_pool_release(backend_, &large_pool_),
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
    ASSERT_EQ(nalloc_small_thread_register(&small_, 0U, &thread_).outcome,
              NALLOC_SMALL_OK);
    if (register_peer) {
      ASSERT_EQ(nalloc_small_thread_register(&small_, 1U, &peer_).outcome,
                NALLOC_SMALL_OK);
    }
  }

  std::uintptr_t allocate(std::size_t size, std::size_t alignment = 16U) {
    std::uintptr_t address = 0U;
    EXPECT_EQ(nalloc_allocation_allocate_checked(&runtime_, &thread_, size,
                                                 alignment, &address)
                  .outcome,
              NALLOC_DISPATCH_OK);
    return address;
  }

  nalloc_page_kind kind_of(std::uintptr_t address) const {
    const nalloc_page_id page =
        nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
    const auto descriptor_address =
        nalloc_geometry_descriptor_unchecked(&layout_.geometry, page);
    // Test follows publication and intentionally inspects shadow metadata.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    const auto descriptor =
        *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
    // NOLINTEND(performance-no-int-to-ptr)
    return nalloc_page_descriptor_kind(descriptor);
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  nalloc_large_pool large_pool_{};
  std::array<nalloc_slab_density_policy, NALLOC_SIZE_CLASS_COUNT> density_{};
  nalloc_small_runtime small_{};
  nalloc_medium_runtime medium_{};
  nalloc_large_runtime large_{};
  nalloc_allocation_runtime runtime_{};
  nalloc_small_thread thread_{};
  nalloc_small_thread peer_{};
  bool ready_{};
};

TEST(AllocationRuntime, FreezesCompactCompositionAndOutcomes) {
  EXPECT_EQ(sizeof(nalloc_allocation_result), 2U);
  EXPECT_EQ(sizeof(nalloc_allocation_runtime), sizeof(void *) * 4U);
  EXPECT_FALSE(nalloc_allocation_runtime_is_canonical(nullptr));
}

TEST_F(AllocationRuntimePlatform, DispatchesAllRegimesAndReportsUsableSize) {
  require_runtime();
  const std::size_t medium_limit =
      nalloc_allocation_policy_medium_limit(runtime_.policy);
  const std::array<std::size_t, 3U> requests{
      64U, NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U, medium_limit + 1U};
  const std::array<nalloc_page_kind, 3U> expected_kinds{
      NALLOC_PAGE_KIND_SLAB, NALLOC_PAGE_KIND_PAGE_RUN, NALLOC_PAGE_KIND_LARGE};

  for (std::size_t index = 0U; index < requests.size(); ++index) {
    const std::uintptr_t address = allocate(requests[index]);
    ASSERT_NE(address, 0U);
    EXPECT_EQ(kind_of(address), expected_kinds[index]);
    std::size_t usable = 0U;
    ASSERT_TRUE(
        nalloc_allocation_usable_size_checked(&runtime_, address, &usable));
    EXPECT_GE(usable, requests[index]);
    if (expected_kinds[index] == NALLOC_PAGE_KIND_PAGE_RUN ||
        expected_kinds[index] == NALLOC_PAGE_KIND_LARGE) {
      EXPECT_EQ(usable % layout_.page_size, 0U);
      EXPECT_LT(usable - requests[index], layout_.page_size);
    }
    EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, address)
                  .outcome,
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
  EXPECT_EQ(kind_of(over_aligned), NALLOC_PAGE_KIND_LARGE);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, zero).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, aligned)
                .outcome,
            NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, over_aligned)
          .outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &thread_, 0U).outcome,
      NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, RejectsMalformedAndInteriorPointers) {
  require_runtime();
  std::uintptr_t unchanged = std::uintptr_t{0x1234};
  EXPECT_EQ(nalloc_allocation_allocate_checked(&runtime_, &thread_, 64U, 24U,
                                               &unchanged)
                .outcome,
            NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});
  EXPECT_EQ(nalloc_allocation_allocate_checked(&runtime_, &thread_,
                                               NALLOC_LARGE_ZONE_MAX_BYTES + 1U,
                                               16U, &unchanged)
                .outcome,
            NALLOC_DISPATCH_UNSUPPORTED);
  EXPECT_EQ(unchanged, std::uintptr_t{0x1234});

  const std::uintptr_t address = allocate(64U);
  std::size_t usable = 77U;
  EXPECT_FALSE(
      nalloc_allocation_usable_size_checked(&runtime_, address + 1U, &usable));
  EXPECT_EQ(usable, 77U);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &thread_, address + 1U)
          .outcome,
      NALLOC_DISPATCH_INVALID);
  EXPECT_EQ(nalloc_allocation_deallocate_checked(&runtime_, &thread_, address)
                .outcome,
            NALLOC_DISPATCH_OK);
}

TEST_F(AllocationRuntimePlatform, RoutesCrossThreadFreesWithoutPayloadAccess) {
  require_runtime(true);
  const std::uintptr_t small = allocate(64U);
  const std::uintptr_t medium = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U);
  EXPECT_EQ(
      nalloc_allocation_deallocate_unchecked(&runtime_, &peer_, small).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(
      nalloc_allocation_deallocate_checked(&runtime_, &peer_, medium).outcome,
      NALLOC_DISPATCH_OK);
  EXPECT_EQ(nalloc_medium_drain_returned(&medium_, &thread_.domain).outcome,
            NALLOC_MEDIUM_OK);
}

} // namespace
