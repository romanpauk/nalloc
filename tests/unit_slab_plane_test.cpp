#include <array>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/unit_slab_plane.h"

namespace {

struct LayoutOwner {
  const nalloc_vm_backend *backend{};
  nalloc_geometry_layout layout{};

  bool initialize() {
    backend = nalloc_vm_platform_backend();
    return backend != nullptr &&
           nalloc_geometry_layout_bootstrap(backend, NALLOC_GEOMETRY_G1,
                                            &layout) == NALLOC_VM_OK;
  }

  ~LayoutOwner() {
    if (backend != nullptr &&
        nalloc_geometry_layout_has_reservations(&layout)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend, &layout), NALLOC_VM_OK);
    }
  }
};

TEST(UnitSlabPlane, PreparesPublishesResolvesAndRestoresExternalRecords) {
  LayoutOwner owner;
  ASSERT_TRUE(owner.initialize());
  const nalloc_page_id anchor = nalloc_page_id_make(UINT32_C(512));
  const nalloc_owner_token owner_token = nalloc_owner_token_make(UINT32_C(73));
  nalloc_unit_slab_plane_records records{};
  ASSERT_EQ(nalloc_unit_slab_plane_prepare(&owner.layout, owner.backend, anchor,
                                           owner_token, &records)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  ASSERT_NE(records.head, nullptr);
  ASSERT_NE(records.local, nullptr);
  ASSERT_NE(records.remote, nullptr);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(records.head),
            owner.layout.bases[NALLOC_GEOMETRY_REGION_RUN] +
                static_cast<std::uintptr_t>(anchor.value) *
                    NALLOC_GEOMETRY_RUN_RECORD_BYTES);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(records.local),
            owner.layout.bases[NALLOC_GEOMETRY_REGION_LOCAL] +
                static_cast<std::uintptr_t>(anchor.value) *
                    NALLOC_GEOMETRY_LOCAL_RECORD_BYTES);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(records.remote),
            owner.layout.bases[NALLOC_GEOMETRY_REGION_REMOTE] +
                static_cast<std::uintptr_t>(anchor.value) *
                    NALLOC_GEOMETRY_REMOTE_RECORD_BYTES);

  ASSERT_TRUE(nalloc_unit_slab_plane_publish(
      &owner.layout.geometry, anchor, owner_token, UINT32_C(19), 512U,
      NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED, records));
  const nalloc_unit_slab_plane_records arithmetic =
      nalloc_unit_slab_plane_records_unchecked(&owner.layout, anchor);
  EXPECT_EQ(arithmetic.head, records.head);
  EXPECT_EQ(arithmetic.local, records.local);
  EXPECT_EQ(arithmetic.remote, records.remote);
  nalloc_unit_slab_plane_records resolved{};
  ASSERT_TRUE(nalloc_unit_slab_plane_resolve(&owner.layout, anchor, &resolved));
  EXPECT_EQ(resolved.head, records.head);
  EXPECT_EQ(resolved.local, records.local);
  EXPECT_EQ(resolved.remote, records.remote);
  EXPECT_EQ(resolved.head->anchor.value, anchor.value);
  EXPECT_EQ(resolved.head->owner.value, owner_token.value);
  EXPECT_EQ(resolved.head->generation, 19U);
  EXPECT_EQ(resolved.head->cell_count, 512U);

  ASSERT_TRUE(nalloc_unit_slab_return_local_checked(records.local, 512U, 0U));
  ASSERT_TRUE(
      nalloc_unit_slab_return_remote_checked(records.remote, 512U, 511U));
  EXPECT_FALSE(nalloc_unit_slab_plane_restore(records));
  std::array<std::uint64_t, NALLOC_UNIT_SLAB_WORDS> returned{};
  nalloc_unit_slab_drain_summary drained{};
  ASSERT_TRUE(nalloc_unit_slab_drain_checked(records.local, records.remote,
                                             512U, returned.data(), &drained));
  EXPECT_EQ(returned[0], UINT64_C(1));
  EXPECT_EQ(returned[7], UINT64_C(1) << 63U);
  EXPECT_TRUE(nalloc_unit_slab_plane_restore(records));
  EXPECT_FALSE(
      nalloc_unit_slab_plane_resolve(&owner.layout, anchor, &resolved));
}

TEST(UnitSlabPlane, RejectsInvalidInputsWithoutChangingOutput) {
  LayoutOwner owner;
  ASSERT_TRUE(owner.initialize());
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_unit_slab_plane_records sentinel{
      reinterpret_cast<nalloc_unit_slab_head *>(1U),
      reinterpret_cast<nalloc_unit_slab_local_returns *>(2U),
      reinterpret_cast<nalloc_unit_slab_remote_returns *>(3U),
  };
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_unit_slab_plane_records records = sentinel;
  EXPECT_EQ(nalloc_unit_slab_plane_prepare(
                &owner.layout, owner.backend, nalloc_page_id_invalid(),
                nalloc_owner_token_make(UINT32_C(1)), &records)
                .outcome,
            NALLOC_METADATA_TRANSACTION_INVALID);
  EXPECT_EQ(records.head, sentinel.head);
  EXPECT_EQ(records.local, sentinel.local);
  EXPECT_EQ(records.remote, sentinel.remote);
  EXPECT_FALSE(nalloc_unit_slab_plane_publish(
      &owner.layout.geometry, nalloc_page_id_make(0U),
      nalloc_owner_token_make(UINT32_C(1)), 1U, 0U, 0U, sentinel));
}

} // namespace
