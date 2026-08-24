#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "nalloc/internal/geometry_bootstrap.h"

namespace {

struct SyntheticVm {
  static constexpr std::size_t default_page_size = 4096U;
  static constexpr std::size_t max_regions = 32U;

  std::array<nalloc_vm_region, max_regions> live{};
  std::array<unsigned int, 8> failed_reserve_calls{};
  std::array<std::uintptr_t, max_regions> released_bases{};
  std::uintptr_t next_base{UINT64_C(0x100000000)};
  unsigned int reserve_calls{};
  unsigned int release_calls{};
  unsigned int commit_calls{};
  unsigned int release_failure_call{};
  std::size_t page_size{default_page_size};
};

bool synthetic_should_fail_reserve(const SyntheticVm &fake, unsigned int call) {
  for (const unsigned int failed_call : fake.failed_reserve_calls) {
    if (failed_call == call) {
      return true;
    }
  }
  return false;
}

nalloc_vm_status synthetic_query(void *context, nalloc_vm_info *info) {
  const auto &fake = *static_cast<SyntheticVm *>(context);
  *info = {fake.page_size, fake.page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status synthetic_reserve(void *context, std::size_t bytes,
                                   std::size_t alignment,
                                   nalloc_vm_region *region) {
  auto &fake = *static_cast<SyntheticVm *>(context);
  ++fake.reserve_calls;
  if (synthetic_should_fail_reserve(fake, fake.reserve_calls)) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  std::uintptr_t base = 0U;
  if (!nalloc_uintptr_align_up_checked(fake.next_base, alignment, &base)) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  std::uintptr_t end = 0U;
  if (!nalloc_uintptr_range_end_checked(base, bytes, &end) ||
      end > std::numeric_limits<std::uintptr_t>::max() - alignment) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  for (nalloc_vm_region &entry : fake.live) {
    if (entry.base == 0U) {
      entry = {base, bytes};
      *region = entry;
      fake.next_base = end + alignment;
      return NALLOC_VM_OK;
    }
  }
  return NALLOC_VM_OUT_OF_MEMORY;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status synthetic_range(void *context, std::uintptr_t address,
                                 std::size_t bytes) {
  auto &fake = *static_cast<SyntheticVm *>(context);
  ++fake.commit_calls;
  static_cast<void>(address);
  static_cast<void>(bytes);
  return NALLOC_VM_SYSTEM_ERROR;
}

nalloc_vm_status synthetic_protect(void *context, std::uintptr_t address,
                                   std::size_t bytes, nalloc_vm_access access) {
  static_cast<void>(access);
  return synthetic_range(context, address, bytes);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_status synthetic_release(void *context, nalloc_vm_region region) {
  auto &fake = *static_cast<SyntheticVm *>(context);
  ++fake.release_calls;
  if (fake.release_failure_call == fake.release_calls) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  for (nalloc_vm_region &entry : fake.live) {
    if (entry.base == region.base && entry.bytes == region.bytes) {
      fake.released_bases[fake.release_calls - 1U] = region.base;
      entry = {};
      return NALLOC_VM_OK;
    }
  }
  return NALLOC_VM_INVALID_ARGUMENT;
}

nalloc_vm_backend synthetic_backend(SyntheticVm &fake) {
  return {
      &fake,           synthetic_query, synthetic_reserve, synthetic_range,
      synthetic_range, synthetic_range, synthetic_protect, synthetic_release};
}

std::size_t live_region_count(const SyntheticVm &fake) {
  std::size_t count = 0U;
  for (const nalloc_vm_region region : fake.live) {
    count += region.base != 0U ? 1U : 0U;
  }
  return count;
}

TEST(GeometryBootstrap, ReservesEveryGuardedWindowWithoutCommitting) {
  SyntheticVm fake;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  ASSERT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_OK);
  EXPECT_EQ(layout.geometry.profile, NALLOC_GEOMETRY_G16);
  EXPECT_EQ(layout.geometry.page_count, UINT32_MAX);
  EXPECT_EQ(layout.page_size, SyntheticVm::default_page_size);
  EXPECT_EQ(fake.reserve_calls, NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_EQ(fake.commit_calls, 0U);
  EXPECT_EQ(live_region_count(fake), NALLOC_GEOMETRY_REGION_COUNT);

  const std::size_t chunk_alignment =
      SyntheticVm::default_page_size * NALLOC_CHUNK_PAGES;
  for (std::uint8_t index = 0U; index < NALLOC_GEOMETRY_REGION_COUNT; ++index) {
    const std::size_t alignment = index == NALLOC_GEOMETRY_REGION_PAYLOAD
                                      ? chunk_alignment
                                      : SyntheticVm::default_page_size;
    EXPECT_EQ(layout.reservations[index].base % alignment, 0U);
    EXPECT_EQ(layout.bases[index], layout.reservations[index].base + alignment);
    EXPECT_EQ(layout.reservations[index].bytes,
              layout.usable_bytes[index] + alignment +
                  SyntheticVm::default_page_size);
    EXPECT_EQ(layout.bases[index] % alignment, 0U);
  }
  EXPECT_EQ(layout.geometry.user_base,
            layout.bases[NALLOC_GEOMETRY_REGION_PAYLOAD]);
  EXPECT_EQ(layout.geometry.descriptor_base,
            layout.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR]);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR],
            std::size_t{32U} * 1024U * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_LOCAL],
            std::size_t{256U} * 1024U * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_REMOTE],
            std::size_t{256U} * 1024U * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN],
            std::size_t{128U} * 1024U * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK],
            std::size_t{1U} * 1024U * 1024U * 1024U);

  EXPECT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G1, &layout),
      NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(fake.reserve_calls, NALLOC_GEOMETRY_REGION_COUNT);

  ASSERT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
  EXPECT_FALSE(nalloc_geometry_layout_has_reservations(&layout));
  EXPECT_EQ(live_region_count(fake), 0U);
  EXPECT_EQ(fake.release_calls, NALLOC_GEOMETRY_REGION_COUNT);
}

TEST(GeometryBootstrap, ScalesShadowsWithNativePageSize) {
  SyntheticVm fake;
  fake.page_size = std::size_t{64U} * 1024U;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  ASSERT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G1, &layout),
      NALLOC_VM_OK);
  EXPECT_EQ(layout.geometry.page_shift, 16U);
  EXPECT_EQ(layout.geometry.page_count, UINT32_C(1) << 24U);
  EXPECT_EQ(layout.geometry.chunk_count, UINT32_C(1) << 15U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR],
            std::size_t{128U} * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_LOCAL],
            std::size_t{1U} * 1024U * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_REMOTE],
            std::size_t{1U} * 1024U * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN],
            std::size_t{512U} * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK],
            std::size_t{8U} * 1024U * 1024U);
  EXPECT_EQ(layout.bases[NALLOC_GEOMETRY_REGION_PAYLOAD] %
                (fake.page_size * NALLOC_CHUNK_PAGES),
            0U);
  EXPECT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
}

TEST(GeometryBootstrap, RollsBackPartialProfileBeforeFallingBack) {
  SyntheticVm fake;
  fake.failed_reserve_calls[0] = 3U;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  ASSERT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_OK);
  EXPECT_EQ(layout.geometry.profile, NALLOC_GEOMETRY_G4);
  EXPECT_EQ(fake.reserve_calls, 9U);
  EXPECT_EQ(fake.release_calls, 2U);
  EXPECT_EQ(live_region_count(fake), NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_GT(fake.released_bases[0], fake.released_bases[1]);
  EXPECT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
  EXPECT_EQ(live_region_count(fake), 0U);
}

TEST(GeometryBootstrap, LeavesNoReservationsWhenEveryProfileFails) {
  SyntheticVm fake;
  fake.failed_reserve_calls[0] = 1U;
  fake.failed_reserve_calls[1] = 2U;
  fake.failed_reserve_calls[2] = 3U;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  EXPECT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(fake.reserve_calls, NALLOC_GEOMETRY_PROFILE_COUNT);
  EXPECT_EQ(fake.release_calls, 0U);
  EXPECT_FALSE(nalloc_geometry_layout_has_reservations(&layout));
  EXPECT_EQ(live_region_count(fake), 0U);
}

TEST(GeometryBootstrap, PreservesHandleWhenRollbackReleaseFails) {
  SyntheticVm fake;
  fake.failed_reserve_calls[0] = 3U;
  fake.release_failure_call = 1U;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  EXPECT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_SYSTEM_ERROR);
  EXPECT_TRUE(nalloc_geometry_layout_has_reservations(&layout));
  EXPECT_EQ(live_region_count(fake), 1U);
  EXPECT_EQ(layout.geometry.page_count, 0U);

  ASSERT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
  EXPECT_FALSE(nalloc_geometry_layout_has_reservations(&layout));
  EXPECT_EQ(live_region_count(fake), 0U);
}

TEST(GeometryBootstrap, NamesRegionsAndRejectsInvalidRequests) {
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_PAYLOAD),
               "payload");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_DESCRIPTOR),
               "descriptor");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_LOCAL),
               "local");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_REMOTE),
               "remote");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_RUN), "run");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_CHUNK),
               "chunk");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_COUNT),
               "invalid");

  SyntheticVm fake;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  EXPECT_EQ(nalloc_geometry_layout_bootstrap(
                &backend, NALLOC_GEOMETRY_PROFILE_COUNT, &layout),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(nalloc_geometry_layout_release(&backend, &layout),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(fake.reserve_calls, 0U);
}

TEST(GeometryBootstrap, PlatformBackendCanCreateSmallestProfile) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  nalloc_geometry_layout layout{};
  const nalloc_vm_status status =
      nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1, &layout);
  if (status != NALLOC_VM_OK) {
    if (nalloc_geometry_layout_has_reservations(&layout)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
    }
    GTEST_SKIP() << "platform address space cannot host G1";
  }
  EXPECT_EQ(layout.geometry.profile, NALLOC_GEOMETRY_G1);
  EXPECT_EQ(layout.geometry.user_base,
            layout.bases[NALLOC_GEOMETRY_REGION_PAYLOAD]);
  EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
}

} // namespace
