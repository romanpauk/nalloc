#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

#include <gtest/gtest.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/large_partition.h"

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
  unsigned int failed_commit_call{};
  unsigned int release_failure_call{};
  std::size_t page_size{default_page_size};
  alignas(64U * 1024U)
      std::array<std::byte, std::size_t{4U} * 64U * 1024U> root_storage{};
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
  std::size_t live_count = 0U;
  for (const nalloc_vm_region entry : fake.live) {
    live_count += entry.base != 0U ? 1U : 0U;
  }
  std::uintptr_t base = 0U;
  if (live_count == NALLOC_GEOMETRY_REGION_COUNT - 1U) {
    if (!nalloc_uintptr_align_up_checked(
            reinterpret_cast<std::uintptr_t>(fake.root_storage.data()),
            alignment, &base) ||
        base < reinterpret_cast<std::uintptr_t>(fake.root_storage.data()) ||
        bytes > fake.root_storage.size() -
                    static_cast<std::size_t>(base -
                                             reinterpret_cast<std::uintptr_t>(
                                                 fake.root_storage.data()))) {
      return NALLOC_VM_OUT_OF_MEMORY;
    }
  } else if (!nalloc_uintptr_align_up_checked(fake.next_base, alignment,
                                              &base)) {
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
      if (live_count != NALLOC_GEOMETRY_REGION_COUNT - 1U) {
        fake.next_base = end + alignment;
      }
      return NALLOC_VM_OK;
    }
  }
  return NALLOC_VM_OUT_OF_MEMORY;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status synthetic_commit(void *context, std::uintptr_t address,
                                  std::size_t bytes) {
  auto &fake = *static_cast<SyntheticVm *>(context);
  ++fake.commit_calls;
  if (fake.failed_commit_call == fake.commit_calls) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  const std::uintptr_t storage_begin =
      reinterpret_cast<std::uintptr_t>(fake.root_storage.data());
  std::uintptr_t storage_end = 0U;
  std::uintptr_t range_end = 0U;
  if (!nalloc_uintptr_range_end_checked(storage_begin, fake.root_storage.size(),
                                        &storage_end) ||
      !nalloc_uintptr_range_end_checked(address, bytes, &range_end) ||
      address < storage_begin || range_end > storage_end) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status synthetic_range(void *, std::uintptr_t, std::size_t) {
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
  return {&fake,
          synthetic_query,
          synthetic_reserve,
          synthetic_commit,
          synthetic_range,
          synthetic_range,
          synthetic_protect,
          synthetic_release,
          nalloc_vm_unsupported_huge_page};
}

std::size_t live_region_count(const SyntheticVm &fake) {
  std::size_t count = 0U;
  for (const nalloc_vm_region region : fake.live) {
    count += region.base != 0U ? 1U : 0U;
  }
  return count;
}

TEST(GeometryBootstrap, ReservesEveryGuardedWindowAndOnlyCommitsRoot) {
  SyntheticVm fake;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  ASSERT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_OK);
  EXPECT_EQ(layout.geometry.profile, NALLOC_GEOMETRY_G16);
  EXPECT_EQ(layout.geometry.page_count, UINT32_MAX);
  EXPECT_EQ(layout.ordinary_chunk_count, 7340032U);
  EXPECT_EQ(layout.page_size, SyntheticVm::default_page_size);
  EXPECT_EQ(layout.huge_page_size, 0U);
  EXPECT_EQ(layout.vm_capabilities, 0U);
  EXPECT_EQ(fake.reserve_calls, NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_EQ(fake.commit_calls, 1U);
  EXPECT_EQ(live_region_count(fake), NALLOC_GEOMETRY_REGION_COUNT);

  const std::size_t payload_alignment = NALLOC_LARGE_ZONE_MAX_BYTES;
  for (std::uint8_t index = 0U; index < NALLOC_GEOMETRY_REGION_COUNT; ++index) {
    const std::size_t alignment = index == NALLOC_GEOMETRY_REGION_PAYLOAD
                                      ? payload_alignment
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
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE],
            std::size_t{64U} * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST],
            std::size_t{256U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY],
            std::size_t{256U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE],
            std::size_t{70276U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE],
            std::size_t{256U} * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE],
            std::size_t{1U} * 1024U * 1024U * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT],
            std::size_t{140U} * 1024U);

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
  EXPECT_EQ(layout.ordinary_chunk_count, layout.geometry.chunk_count);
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
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE],
            std::size_t{256U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST],
            std::size_t{256U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY],
            std::size_t{256U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE],
            std::size_t{64U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE],
            std::size_t{64U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE],
            std::size_t{256U} * 1024U);
  EXPECT_EQ(layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT],
            std::size_t{64U} * 1024U);
  EXPECT_EQ(layout.bases[NALLOC_GEOMETRY_REGION_PAYLOAD] %
                (fake.page_size * NALLOC_CHUNK_PAGES),
            0U);
  EXPECT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
}

TEST(GeometryBootstrap, MapsLifecycleAndCommitHierarchyWithArithmetic) {
  SyntheticVm fake;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  ASSERT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_OK);

  std::uintptr_t first_lifecycle = 0U;
  std::uintptr_t last_lifecycle = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_lifecycle_record_checked(
      &layout, nalloc_chunk_id_make(0U), &first_lifecycle));
  ASSERT_TRUE(nalloc_geometry_layout_lifecycle_record_checked(
      &layout, nalloc_chunk_id_make(layout.geometry.chunk_count - 1U),
      &last_lifecycle));
  EXPECT_EQ(first_lifecycle, layout.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE]);
  EXPECT_EQ(last_lifecycle,
            first_lifecycle +
                static_cast<std::uintptr_t>(layout.geometry.chunk_count - 1U) *
                    NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES);

  nalloc_geometry_commit_location lifecycle_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE, first_lifecycle,
      &lifecycle_location));
  EXPECT_EQ(lifecycle_location.target_page, first_lifecycle);
  EXPECT_EQ(lifecycle_location.state_page,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE]);
  EXPECT_EQ(lifecycle_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE]);
  EXPECT_EQ(lifecycle_location.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT]);
  nalloc_geometry_commit_location last_lifecycle_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE, last_lifecycle,
      &last_lifecycle_location));
  EXPECT_LT(last_lifecycle_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE]);
  EXPECT_LT(last_lifecycle_location.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT]);

  std::uintptr_t first_chunk = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_chunk_record_checked(
      &layout, nalloc_chunk_id_make(0U), &first_chunk));
  nalloc_geometry_commit_location chunk_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_CHUNK, first_chunk, &chunk_location));
  const std::size_t lifecycle_state_bytes =
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] / layout.page_size *
      NALLOC_METADATA_COMMIT_RECORD_BYTES;
  EXPECT_EQ(chunk_location.target_page, first_chunk);
  EXPECT_EQ(chunk_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                lifecycle_state_bytes);
  EXPECT_EQ(chunk_location.state_page, chunk_location.state_record);
  EXPECT_EQ(chunk_location.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] +
                lifecycle_state_bytes / layout.page_size *
                    NALLOC_METADATA_COMMIT_RECORD_BYTES);

  std::uintptr_t last_chunk = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_chunk_record_checked(
      &layout, nalloc_chunk_id_make(layout.geometry.chunk_count - 1U),
      &last_chunk));
  nalloc_geometry_commit_location last_chunk_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_CHUNK, last_chunk, &last_chunk_location));
  EXPECT_LT(last_chunk_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE]);
  EXPECT_LT(last_chunk_location.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT]);

  const std::uintptr_t first_descriptor =
      layout.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR];
  nalloc_geometry_commit_location descriptor_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR, first_descriptor,
      &descriptor_location));
  const std::size_t chunk_state_bytes =
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] / layout.page_size *
      NALLOC_METADATA_COMMIT_RECORD_BYTES;
  EXPECT_EQ(descriptor_location.target_page, first_descriptor);
  EXPECT_EQ(descriptor_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                lifecycle_state_bytes + chunk_state_bytes);
  EXPECT_EQ(descriptor_location.state_page, descriptor_location.state_record);
  EXPECT_EQ(descriptor_location.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] +
                (lifecycle_state_bytes + chunk_state_bytes) / layout.page_size *
                    NALLOC_METADATA_COMMIT_RECORD_BYTES);

  uintptr_t last_descriptor = 0U;
  ASSERT_TRUE(nalloc_geometry_descriptor_checked(
      &layout.geometry,
      nalloc_page_id_make(layout.geometry.page_count - UINT32_C(1)),
      &last_descriptor));
  nalloc_geometry_commit_location last_descriptor_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_DESCRIPTOR, last_descriptor,
      &last_descriptor_location));
  EXPECT_LT(last_descriptor_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE]);
  EXPECT_LT(last_descriptor_location.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT]);

  std::uintptr_t first_manifest = 0U;
  std::uintptr_t last_manifest = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_manifest_record_checked(&layout, 0U,
                                                             &first_manifest));
  ASSERT_TRUE(nalloc_geometry_layout_manifest_record_checked(
      &layout, NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT - 1U, &last_manifest));
  EXPECT_EQ(first_manifest, layout.bases[NALLOC_GEOMETRY_REGION_MANIFEST]);
  EXPECT_EQ(last_manifest,
            first_manifest + static_cast<std::uintptr_t>(
                                 NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT - 1U) *
                                 NALLOC_GEOMETRY_MANIFEST_RECORD_BYTES);
  nalloc_geometry_commit_location manifest_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_MANIFEST, first_manifest,
      &manifest_location));
  const std::size_t descriptor_state_bytes =
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] /
      layout.page_size * NALLOC_METADATA_COMMIT_RECORD_BYTES;
  EXPECT_EQ(manifest_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                lifecycle_state_bytes + chunk_state_bytes +
                descriptor_state_bytes);
  nalloc_geometry_commit_location last_manifest_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_MANIFEST, last_manifest,
      &last_manifest_location));
  EXPECT_LT(last_manifest_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE]);
  EXPECT_FALSE(nalloc_geometry_layout_manifest_record_checked(
      &layout, NALLOC_GEOMETRY_MANIFEST_RECORD_COUNT, &last_manifest));

  std::uintptr_t first_registry = 0U;
  std::uintptr_t last_registry = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_registry_record_checked(&layout, 0U,
                                                             &first_registry));
  ASSERT_TRUE(nalloc_geometry_layout_registry_record_checked(
      &layout, NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT - 1U, &last_registry));
  EXPECT_EQ(first_registry, layout.bases[NALLOC_GEOMETRY_REGION_REGISTRY]);
  EXPECT_EQ(last_registry,
            first_registry + static_cast<std::uintptr_t>(
                                 NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT - 1U) *
                                 NALLOC_GEOMETRY_REGISTRY_RECORD_BYTES);
  nalloc_geometry_commit_location registry_location{};
  ASSERT_TRUE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_REGISTRY, first_registry,
      &registry_location));
  const std::size_t manifest_state_bytes =
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST] / layout.page_size *
      NALLOC_METADATA_COMMIT_RECORD_BYTES;
  EXPECT_EQ(registry_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                lifecycle_state_bytes + chunk_state_bytes +
                descriptor_state_bytes + manifest_state_bytes);
  EXPECT_FALSE(nalloc_geometry_layout_registry_record_checked(
      &layout, NALLOC_GEOMETRY_REGISTRY_RECORD_COUNT, &last_registry));

  nalloc_geometry_run_commit_location first_run_location{};
  ASSERT_TRUE(nalloc_geometry_layout_run_commit_location_checked(
      &layout, nalloc_page_id_make(0U), &first_run_location));
  const std::size_t primary_target_units =
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] / layout.page_size +
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] / layout.page_size +
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] /
          layout.page_size +
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_MANIFEST] / layout.page_size +
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_REGISTRY] / layout.page_size;
  EXPECT_EQ(first_run_location.record,
            layout.bases[NALLOC_GEOMETRY_REGION_RUN]);
  EXPECT_EQ(first_run_location.target_page, first_run_location.record);
  EXPECT_EQ(first_run_location.state_page,
            layout.bases[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE]);
  EXPECT_EQ(first_run_location.state_record, first_run_location.state_page);
  EXPECT_EQ(first_run_location.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                primary_target_units * NALLOC_METADATA_COMMIT_RECORD_BYTES);
  EXPECT_EQ(first_run_location.root_page,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                primary_target_units * NALLOC_METADATA_COMMIT_RECORD_BYTES /
                    layout.page_size * layout.page_size);
  EXPECT_EQ(first_run_location.top_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] +
                primary_target_units /
                    (layout.page_size / NALLOC_METADATA_COMMIT_RECORD_BYTES) *
                    NALLOC_METADATA_COMMIT_RECORD_BYTES);

  nalloc_geometry_run_commit_location last_run_location{};
  ASSERT_TRUE(nalloc_geometry_layout_run_commit_location_checked(
      &layout, nalloc_page_id_make(layout.geometry.page_count - UINT32_C(1)),
      &last_run_location));
  EXPECT_LT(last_run_location.record,
            layout.bases[NALLOC_GEOMETRY_REGION_RUN] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN]);
  EXPECT_LT(last_run_location.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE]);
  EXPECT_LT(last_run_location.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE]);
  EXPECT_LT(last_run_location.top_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT]);
  EXPECT_FALSE(nalloc_geometry_layout_run_commit_location_checked(
      &layout, nalloc_page_id_make(layout.geometry.page_count),
      &last_run_location));

  nalloc_geometry_slab_commit_location first_local_slab{};
  ASSERT_TRUE(nalloc_geometry_layout_slab_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_LOCAL, nalloc_page_id_make(0U),
      &first_local_slab));
  EXPECT_EQ(first_local_slab.record,
            layout.bases[NALLOC_GEOMETRY_REGION_LOCAL]);
  EXPECT_EQ(first_local_slab.target_page, first_local_slab.record);
  EXPECT_EQ(first_local_slab.state_page,
            layout.bases[NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE]);
  EXPECT_EQ(first_local_slab.state_record, first_local_slab.state_page);
  const std::size_t run_state_pages =
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE] /
      layout.page_size;
  EXPECT_EQ(first_local_slab.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                (primary_target_units + run_state_pages) *
                    NALLOC_METADATA_COMMIT_RECORD_BYTES);

  nalloc_geometry_slab_commit_location first_remote_slab{};
  ASSERT_TRUE(nalloc_geometry_layout_slab_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_REMOTE, nalloc_page_id_make(0U),
      &first_remote_slab));
  EXPECT_EQ(first_remote_slab.record,
            layout.bases[NALLOC_GEOMETRY_REGION_REMOTE]);
  const std::size_t local_shadow_pages =
      layout.usable_bytes[NALLOC_GEOMETRY_REGION_LOCAL] / layout.page_size;
  EXPECT_EQ(first_remote_slab.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE] +
                local_shadow_pages * NALLOC_METADATA_COMMIT_RECORD_BYTES);

  nalloc_geometry_slab_commit_location last_remote_slab{};
  ASSERT_TRUE(nalloc_geometry_layout_slab_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_REMOTE,
      nalloc_page_id_make(layout.geometry.page_count - UINT32_C(1)),
      &last_remote_slab));
  EXPECT_LT(last_remote_slab.record,
            layout.bases[NALLOC_GEOMETRY_REGION_REMOTE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_REMOTE]);
  EXPECT_LT(last_remote_slab.state_record,
            layout.bases[NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE]);
  EXPECT_LT(last_remote_slab.root_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE]);
  EXPECT_LT(last_remote_slab.top_record,
            layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] +
                layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT]);
  EXPECT_FALSE(nalloc_geometry_layout_slab_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_RUN, nalloc_page_id_make(0U),
      &last_remote_slab));
  EXPECT_FALSE(nalloc_geometry_layout_slab_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_LOCAL,
      nalloc_page_id_make(layout.geometry.page_count), &last_remote_slab));

  EXPECT_FALSE(nalloc_geometry_layout_lifecycle_record_checked(
      &layout, nalloc_chunk_id_make(layout.geometry.chunk_count),
      &first_lifecycle));
  EXPECT_FALSE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_PAYLOAD,
      layout.bases[NALLOC_GEOMETRY_REGION_PAYLOAD], &chunk_location));
  EXPECT_FALSE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_CHUNK,
      layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] - 1U, &chunk_location));
  EXPECT_FALSE(nalloc_geometry_layout_commit_location_checked(
      &layout, NALLOC_GEOMETRY_REGION_CHUNK,
      layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] +
          layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK],
      &chunk_location));
  nalloc_geometry_layout invalid = layout;
  invalid.page_size = 3U;
  EXPECT_FALSE(nalloc_geometry_layout_commit_location_checked(
      &invalid, NALLOC_GEOMETRY_REGION_CHUNK, first_chunk, &chunk_location));
  invalid = layout;
  invalid.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] = 0U;
  EXPECT_FALSE(nalloc_geometry_layout_commit_location_checked(
      &invalid, NALLOC_GEOMETRY_REGION_CHUNK, first_chunk, &chunk_location));
  invalid = layout;
  invalid.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = 0U;
  EXPECT_FALSE(nalloc_geometry_layout_commit_location_checked(
      &invalid, NALLOC_GEOMETRY_REGION_CHUNK, first_chunk, &chunk_location));
  invalid = layout;
  invalid.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE] =
      std::numeric_limits<std::uintptr_t>::max() - 1U;
  EXPECT_FALSE(nalloc_geometry_layout_lifecycle_record_checked(
      &invalid, nalloc_chunk_id_make(1U), &first_lifecycle));
  EXPECT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
}

TEST(GeometryBootstrap, RollsBackFailedRootCommitBeforeFallingBack) {
  SyntheticVm fake;
  fake.failed_commit_call = 1U;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  ASSERT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_OK);
  EXPECT_EQ(layout.geometry.profile, NALLOC_GEOMETRY_G4);
  EXPECT_EQ(fake.reserve_calls, 2U * NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_EQ(fake.release_calls, NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_EQ(fake.commit_calls, 2U);
  EXPECT_EQ(live_region_count(fake), NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
}

TEST(GeometryBootstrap, PreservesRootHandleWhenCommitCleanupReleaseFails) {
  SyntheticVm fake;
  fake.failed_commit_call = 1U;
  fake.release_failure_call = 1U;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  EXPECT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(layout.geometry.page_count, 0U);
  EXPECT_TRUE(nalloc_geometry_layout_has_reservations(&layout));
  EXPECT_EQ(live_region_count(fake), 1U);
  EXPECT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
  EXPECT_FALSE(nalloc_geometry_layout_has_reservations(&layout));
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
  EXPECT_EQ(fake.reserve_calls, 3U + NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_EQ(fake.release_calls, 2U);
  EXPECT_EQ(live_region_count(fake), NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_GT(fake.released_bases[0], fake.released_bases[1]);
  EXPECT_EQ(nalloc_geometry_layout_release(&backend, &layout), NALLOC_VM_OK);
  EXPECT_EQ(live_region_count(fake), 0U);
}

TEST(GeometryBootstrap, RollsBackFailedRunStateReservationBeforeFallingBack) {
  SyntheticVm fake;
  constexpr unsigned int failed_call =
      NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE + 1U;
  fake.failed_reserve_calls[0] = failed_call;
  const nalloc_vm_backend backend = synthetic_backend(fake);
  nalloc_geometry_layout layout{};
  ASSERT_EQ(
      nalloc_geometry_layout_bootstrap(&backend, NALLOC_GEOMETRY_G16, &layout),
      NALLOC_VM_OK);
  EXPECT_EQ(layout.geometry.profile, NALLOC_GEOMETRY_G4);
  EXPECT_EQ(fake.reserve_calls, failed_call + NALLOC_GEOMETRY_REGION_COUNT);
  EXPECT_EQ(fake.release_calls, failed_call - 1U);
  EXPECT_EQ(live_region_count(fake), NALLOC_GEOMETRY_REGION_COUNT);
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
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_LIFECYCLE),
               "lifecycle");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_MANIFEST),
               "manifest");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_REGISTRY),
               "registry");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_COMMIT_STATE),
               "commit-state");
  EXPECT_STREQ(nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_COMMIT_ROOT),
               "commit-root");
  EXPECT_STREQ(
      nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_RUN_COMMIT_STATE),
      "run-commit-state");
  EXPECT_STREQ(
      nalloc_geometry_region_name(NALLOC_GEOMETRY_REGION_SLAB_COMMIT_STATE),
      "slab-commit-state");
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
  EXPECT_EQ(layout.ordinary_chunk_count, 458752U);
  EXPECT_EQ(layout.geometry.user_base % NALLOC_LARGE_ZONE_MAX_BYTES, 0U);
  EXPECT_EQ(layout.geometry.user_base,
            layout.bases[NALLOC_GEOMETRY_REGION_PAYLOAD]);
  EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
}

} // namespace
