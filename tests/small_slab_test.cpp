#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/small_slab.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t group_count = 1U;
constexpr std::uint32_t owner_value = 43U;

struct FailingCommitBackend {
  const nalloc_vm_backend *inner{};
  unsigned int commit_calls{};
  unsigned int failed_commit_call{};
  std::uintptr_t failed_address{};
  unsigned int advice_calls{};
};

nalloc_vm_status forwarding_query(void *context, nalloc_vm_info *info) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  return failing.inner->query(failing.inner->context, info);
}

nalloc_vm_status forwarding_reserve(void *context, std::size_t bytes,
                                    std::size_t alignment,
                                    nalloc_vm_region *region) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  return failing.inner->reserve(failing.inner->context, bytes, alignment,
                                region);
}

nalloc_vm_status failing_commit(void *context, std::uintptr_t address,
                                std::size_t bytes) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  ++failing.commit_calls;
  if ((failing.failed_commit_call != 0U &&
       failing.commit_calls == failing.failed_commit_call) ||
      (failing.failed_address != 0U && address == failing.failed_address)) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  return failing.inner->commit(failing.inner->context, address, bytes);
}

nalloc_vm_status forwarding_decommit(void *context, std::uintptr_t address,
                                     std::size_t bytes) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  return failing.inner->decommit(failing.inner->context, address, bytes);
}

nalloc_vm_status forwarding_discard(void *context, std::uintptr_t address,
                                    std::size_t bytes) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  return failing.inner->discard(failing.inner->context, address, bytes);
}

nalloc_vm_status forwarding_protect(void *context, std::uintptr_t address,
                                    std::size_t bytes,
                                    nalloc_vm_access access) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  return failing.inner->protect(failing.inner->context, address, bytes, access);
}

nalloc_vm_status forwarding_release(void *context, nalloc_vm_region region) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  return failing.inner->release(failing.inner->context, region);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status recording_huge_advice(void *context, std::uintptr_t address,
                                       std::size_t bytes,
                                       nalloc_vm_huge_page_mode mode) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  if (address == 0U || bytes == 0U || mode != NALLOC_VM_HUGE_PAGE_PREFER) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  ++failing.advice_calls;
  return NALLOC_VM_OK;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_backend make_failing_backend(FailingCommitBackend &failing) {
  return {&failing,           forwarding_query,    forwarding_reserve,
          failing_commit,     forwarding_decommit, forwarding_discard,
          forwarding_protect, forwarding_release,  recording_huge_advice};
}

bool reset_claim_plane() {
  return nalloc_test_chunk_claim_group_reset(0U, nalloc_chunk_id_make(0U),
                                             NALLOC_CHUNK_CLAIM_CAPACITY) &&
         nalloc_test_chunk_claim_directory_reset(0U, group_count);
}

class SmallSlabPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane()) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
    if (status_ != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(&arena_,
                                      nalloc_owner_token_make(owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    acquire_ = nalloc_page_arena_acquire_chunk(
        &arena_, nalloc_test_chunk_claim_directory(),
        nalloc_test_chunk_claim_groups(), group_count, &layout_, backend_, 0U,
        0U, group_count, &chunk);
  }

  void TearDown() override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_arena() {
    if (status_ != NALLOC_VM_OK || acquire_.outcome != NALLOC_PAGE_ARENA_OK) {
      GTEST_SKIP() << "platform could not prepare guarded G1 slab fixture";
    }
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_SYSTEM_ERROR};
  nalloc_page_arena_result acquire_{NALLOC_PAGE_ARENA_INVALID,
                                    NALLOC_VM_SYSTEM_ERROR};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
};

TEST(SmallSlab, HasCompactResultAndRejectsInvalidCreation) {
  EXPECT_EQ(sizeof(nalloc_small_slab_result), 2U);
  EXPECT_EQ(sizeof(nalloc_small_slab_return_lane), 24U);
  nalloc_page_id output = nalloc_page_id_make(91U);
  const nalloc_small_slab_result result = nalloc_small_slab_create(
      nullptr, nullptr, nullptr, nalloc_class_id_make(0U), 0U, &output);
  EXPECT_EQ(result.outcome, NALLOC_SMALL_SLAB_INVALID);
  EXPECT_EQ(output.value, 91U);
}

TEST_F(SmallSlabPlatform, BoundReturnLaneConsumesOnlyItsOwnerSlabRange) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  nalloc_page_id anchor = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, backend_, size_class,
                                     0U, &anchor)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  std::uintptr_t address = 0U;
  ASSERT_TRUE(
      nalloc_small_slab_allocate_local(&layout_, size_class, anchor, &address));

  nalloc_small_slab_return_lane lane{};
  nalloc_small_slab_return_lane_initialize(&lane);
  EXPECT_FALSE(nalloc_small_slab_return_lane_try(&lane, address));
  nalloc_small_slab_return_lane_bind(&lane, &layout_, size_class, anchor);
  EXPECT_TRUE(nalloc_small_slab_return_lane_contains(&lane, address));
  EXPECT_FALSE(nalloc_small_slab_return_lane_try(&lane, lane.payload_base -
                                                            std::uintptr_t{1}));
  EXPECT_FALSE(nalloc_small_slab_return_lane_try(
      &lane, lane.payload_base + (static_cast<std::uintptr_t>(lane.slab_pages)
                                  << NALLOC_SIZE_CLASS_PAGE_SHIFT)));
  EXPECT_TRUE(nalloc_small_slab_return_lane_try(&lane, address));
  EXPECT_TRUE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, anchor));
}

TEST_F(SmallSlabPlatform,
       ActiveExhaustionConsumesRemoteReturnsWithoutPayloadAccess) {
  require_arena();
  for (const std::uint8_t class_value :
       {std::uint8_t{0U},
        static_cast<std::uint8_t>(NALLOC_SIZE_CLASS_COUNT - 1U)}) {
    const nalloc_class_id size_class = nalloc_class_id_make(class_value);
    const nalloc_size_class_record *const record =
        nalloc_size_class_record_for(size_class);
    nalloc_page_id anchor = nalloc_page_id_invalid();
    ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, backend_, size_class,
                                       0U, &anchor)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    std::vector<std::uintptr_t> objects;
    objects.reserve(nalloc_size_class_slot_count(record));
    for (std::uint16_t slot = 0U; slot < nalloc_size_class_slot_count(record);
         ++slot) {
      std::uintptr_t address = 0U;
      ASSERT_TRUE(nalloc_small_slab_allocate_local(&layout_, size_class, anchor,
                                                   &address));
      objects.push_back(address);
    }
    std::uintptr_t unavailable = 0U;
    EXPECT_FALSE(nalloc_small_slab_allocate_remote_returned(
        &layout_, size_class, anchor, &unavailable));

    const std::uintptr_t returned =
        *std::max_element(objects.begin(), objects.end());
    ASSERT_TRUE(nalloc_small_slab_try_return_remote(
        &layout_, nalloc_owner_token_make(owner_value + 1U), returned));
    const std::uintptr_t payload =
        nalloc_geometry_page_address(&layout_.geometry, anchor);
    const std::size_t payload_bytes = nalloc_size_class_slab_bytes(record);
    ASSERT_EQ(nalloc_vm_protect(backend_, payload, payload_bytes,
                                NALLOC_VM_ACCESS_NONE),
              NALLOC_VM_OK);
    std::uintptr_t reused = 0U;
    EXPECT_TRUE(nalloc_small_slab_allocate_remote_returned(&layout_, size_class,
                                                           anchor, &reused));
    EXPECT_EQ(reused, returned);
    ASSERT_EQ(nalloc_vm_protect(backend_, payload, payload_bytes,
                                NALLOC_VM_ACCESS_READ_WRITE),
              NALLOC_VM_OK);

    for (const std::uintptr_t object : objects) {
      nalloc_small_slab_return_local(&layout_, size_class, anchor, object);
    }
    EXPECT_TRUE(
        nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, anchor));
  }
}

TEST_F(SmallSlabPlatform, GuardedPlanePreparesAndResolvesExternalRecords) {
  require_arena();
  const nalloc_page_id anchor = nalloc_page_id_make(7U);
  nalloc_bitmap_plane_records records{};
  EXPECT_FALSE(nalloc_bitmap_plane_resolve(&layout_, anchor, &records));
  EXPECT_EQ(records.local, nullptr);
  EXPECT_EQ(records.remote, nullptr);

  ASSERT_EQ(nalloc_bitmap_plane_prepare(&layout_, anchor,
                                        nalloc_owner_token_make(owner_value),
                                        backend_, &records)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  ASSERT_NE(records.local, nullptr);
  ASSERT_NE(records.remote, nullptr);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(records.local),
            layout_.bases[NALLOC_GEOMETRY_REGION_LOCAL] +
                static_cast<std::uintptr_t>(anchor.value) *
                    NALLOC_GEOMETRY_LOCAL_RECORD_BYTES);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(records.remote),
            layout_.bases[NALLOC_GEOMETRY_REGION_REMOTE] +
                static_cast<std::uintptr_t>(anchor.value) *
                    NALLOC_GEOMETRY_REMOTE_RECORD_BYTES);
  EXPECT_TRUE(nalloc_remote_bitmap_atomics_are_lock_free(records.remote));

  const nalloc_bitmap_plane_records unchanged = records;
  EXPECT_FALSE(nalloc_bitmap_plane_resolve(
      &layout_, nalloc_page_id_make(layout_.geometry.page_count), &records));
  EXPECT_EQ(records.local, unchanged.local);
  EXPECT_EQ(records.remote, unchanged.remote);
}

TEST_F(SmallSlabPlatform, EveryGeneratedClassCompletesOwnerLocalLifecycle) {
  require_arena();
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);

  for (std::uint8_t class_value = 0U; class_value < NALLOC_SIZE_CLASS_COUNT;
       ++class_value) {
    const nalloc_class_id size_class = nalloc_class_id_make(class_value);
    const nalloc_size_class_record *const record =
        nalloc_size_class_record_for(size_class);
    const std::uint16_t slot_count = nalloc_size_class_slot_count(record);
    const std::uint32_t object_size = nalloc_size_class_size(record);
    nalloc_page_id anchor = nalloc_page_id_invalid();
    ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, backend_, size_class,
                                       0U, &anchor)
                  .outcome,
              NALLOC_SMALL_SLAB_OK)
        << "class " << static_cast<unsigned int>(class_value);

    std::vector<std::uintptr_t> objects;
    objects.reserve(slot_count);
    const std::uintptr_t slab_base =
        nalloc_geometry_page_address(&layout_.geometry, anchor);
    for (std::uint16_t slot = 0U; slot < slot_count; ++slot) {
      std::uintptr_t address = 0U;
      ASSERT_TRUE(nalloc_small_slab_try_allocate_local(
          &layout_, owner, size_class, anchor, &address));
      EXPECT_EQ(address,
                slab_base + static_cast<std::uintptr_t>(slot) * object_size);
      EXPECT_EQ(address % NALLOC_SIZE_CLASS_MIN_ALIGNMENT, 0U);
      objects.push_back(address);
    }
    constexpr std::uintptr_t sentinel = std::uintptr_t{0x5a5a};
    std::uintptr_t unchanged = sentinel;
    EXPECT_FALSE(nalloc_small_slab_try_allocate_local(
        &layout_, owner, size_class, anchor, &unchanged));
    EXPECT_EQ(unchanged, sentinel);
    EXPECT_FALSE(
        nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, anchor));

    // A payload marker proves allocator bookkeeping does not overwrite the
    // object while returning it.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    *reinterpret_cast<std::uint8_t *>(objects.back()) = UINT8_C(0xa5);
    // NOLINTEND(performance-no-int-to-ptr)
    std::reverse(objects.begin(), objects.end());
    nalloc_small_slab_return_lane lane{};
    nalloc_small_slab_return_lane_bind(&lane, &layout_, size_class, anchor);
    ASSERT_TRUE(nalloc_small_slab_return_lane_try(&lane, objects.front()));
    for (auto object = objects.begin() + 1; object != objects.end(); ++object) {
      const std::uintptr_t address = *object;
      ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, address));
    }
    // NOLINTBEGIN(performance-no-int-to-ptr)
    EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(objects.front()),
              UINT8_C(0xa5));
    // NOLINTEND(performance-no-int-to-ptr)
    EXPECT_FALSE(
        nalloc_small_slab_try_return_local(&layout_, owner, objects.front()));
    EXPECT_TRUE(
        nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, anchor));
  }
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));
}

TEST_F(SmallSlabPlatform, FinalDenseSlabAdvisesTheCompletePayloadChunkOnce) {
  require_arena();
  const std::size_t chunk_bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  layout_.huge_page_size = chunk_bytes;
  layout_.vm_capabilities |=
      NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE;
  FailingCommitBackend recording{backend_};
  const nalloc_vm_backend advised = make_failing_backend(recording);
  const nalloc_class_id size_class =
      nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT - UINT8_C(1));
  const std::uint16_t slab_pages =
      nalloc_size_class_record_for(size_class)->slab_pages;
  ASSERT_NE(slab_pages, 0U);
  ASSERT_EQ(NALLOC_CHUNK_PAGES % slab_pages, 0U);
  const std::uint16_t slab_count =
      static_cast<std::uint16_t>(NALLOC_CHUNK_PAGES / slab_pages);
  for (std::uint16_t index = 0U; index < slab_count; ++index) {
    nalloc_page_id anchor = nalloc_page_id_invalid();
    ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, &advised, size_class,
                                       0U, &anchor)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
  }
  EXPECT_EQ(recording.advice_calls, 1U);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));
}

TEST_F(SmallSlabPlatform,
       ValidatingPathsRejectWrongRoutingAndInteriorPointers) {
  require_arena();
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  nalloc_geometry_layout unsupported = layout_;
  unsupported.page_size = std::size_t{64U} * 1024U;
  nalloc_page_id unchanged_anchor = nalloc_page_id_make(99U);
  EXPECT_EQ(nalloc_small_slab_create(&arena_, &unsupported, backend_,
                                     size_class, 0U, &unchanged_anchor)
                .outcome,
            NALLOC_SMALL_SLAB_INVALID);
  EXPECT_EQ(unchanged_anchor.value, 99U);
  nalloc_page_id anchor = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, backend_, size_class,
                                     0U, &anchor)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  std::uintptr_t object = 0U;
  ASSERT_TRUE(nalloc_small_slab_try_allocate_local(&layout_, owner, size_class,
                                                   anchor, &object));
  std::uintptr_t unchanged = 77U;
  EXPECT_FALSE(nalloc_small_slab_try_allocate_local(
      &layout_, nalloc_owner_token_make(owner_value + 1U), size_class, anchor,
      &unchanged));
  EXPECT_EQ(unchanged, 77U);
  EXPECT_FALSE(nalloc_small_slab_try_allocate_local(
      &layout_, owner, nalloc_class_id_make(4U), anchor, &unchanged));
  EXPECT_FALSE(
      nalloc_small_slab_try_return_local(&layout_, owner, object + 1U));
  EXPECT_FALSE(nalloc_small_slab_try_return_local(
      &layout_, owner,
      layout_.geometry.user_base +
          static_cast<std::uintptr_t>(NALLOC_CHUNK_PAGES) * layout_.page_size));
  EXPECT_FALSE(nalloc_small_slab_try_return_local(
      &layout_, nalloc_owner_token_make(owner_value + 1U), object));
  EXPECT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  EXPECT_TRUE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, anchor));
}

TEST_F(SmallSlabPlatform, RemoteReturnStaysExternalUntilOwnerDrain) {
  require_arena();
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_owner_token remote_owner =
      nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  nalloc_page_id anchor = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, backend_, size_class,
                                     0U, &anchor)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  std::uintptr_t object = 0U;
  ASSERT_TRUE(nalloc_small_slab_try_allocate_local(&layout_, owner, size_class,
                                                   anchor, &object));
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *reinterpret_cast<std::uint8_t *>(object) = UINT8_C(0x6d);
  // NOLINTEND(performance-no-int-to-ptr)

  EXPECT_FALSE(nalloc_small_slab_try_return_remote(&layout_, owner, object));
  const nalloc_page_id object_page =
      nalloc_geometry_page_id(&layout_.geometry, object);
  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&layout_.geometry, object_page);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  auto *const descriptor =
      reinterpret_cast<nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_page_descriptor saved_descriptor = *descriptor;
  *descriptor = nalloc_page_descriptor_from_raw(
      nalloc_page_descriptor_raw(saved_descriptor) |
      NALLOC_DESCRIPTOR_SLAB_OWNER_MASK);
  EXPECT_FALSE(
      nalloc_small_slab_try_return_remote(&layout_, remote_owner, object));
  *descriptor = saved_descriptor;
  EXPECT_TRUE(
      nalloc_small_slab_try_return_remote(&layout_, remote_owner, object));
  EXPECT_FALSE(
      nalloc_small_slab_try_return_remote(&layout_, remote_owner, object));

  nalloc_bitmap_plane_records records{};
  ASSERT_TRUE(nalloc_bitmap_plane_resolve(&layout_, anchor, &records));
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(records.local),
            nalloc_size_class_slot_count(record) - 1U);
  EXPECT_EQ(
      nalloc_remote_bitmap_pending(records.remote, records.local->word_count),
      1U);
  EXPECT_FALSE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, anchor));

  nalloc_bitmap_drain_result drained{};
  ASSERT_TRUE(nalloc_small_slab_try_drain_remote(&layout_, owner, size_class,
                                                 anchor, &drained));
  EXPECT_EQ(drained.returned_count, 1U);
  EXPECT_FALSE(drained.overlap_with_local);
  EXPECT_EQ(nalloc_local_bitmap_available_if_valid(records.local),
            nalloc_size_class_slot_count(record));
  EXPECT_EQ(
      nalloc_remote_bitmap_pending(records.remote, records.local->word_count),
      0U);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(object), UINT8_C(0x6d));
  // NOLINTEND(performance-no-int-to-ptr)
  EXPECT_TRUE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, anchor));
}

TEST_F(SmallSlabPlatform, RetainedPayloadReuseSkipsCommit) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  nalloc_page_id warmed = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, backend_, size_class,
                                     0U, &warmed)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  ASSERT_TRUE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, warmed));

  FailingCommitBackend failing{backend_, 0U, 1U, 0U};
  const nalloc_vm_backend failing_backend = make_failing_backend(failing);
  nalloc_page_id output = nalloc_page_id_make(123U);
  const nalloc_small_slab_result failed = nalloc_small_slab_create(
      &arena_, &layout_, &failing_backend, size_class, 0U, &output);
  EXPECT_EQ(failed.outcome, NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(failed.operation_status, NALLOC_VM_OK);
  EXPECT_EQ(failing.commit_calls, 0U);
  EXPECT_EQ(output.value, warmed.value);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));

  EXPECT_TRUE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, output));
}

TEST_F(SmallSlabPlatform, FreshPayloadCommitFailureQuarantinesLogicalPages) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_size_class_record *record =
      nalloc_size_class_try_record(size_class);
  ASSERT_NE(record, nullptr);
  const std::uintptr_t payload = layout_.geometry.user_base;
  FailingCommitBackend failing{backend_, 0U, 0U, payload};
  const nalloc_vm_backend failing_backend = make_failing_backend(failing);
  nalloc_page_id output = nalloc_page_id_make(123U);
  const nalloc_small_slab_result failed = nalloc_small_slab_create(
      &arena_, &layout_, &failing_backend, size_class, 0U, &output);
  EXPECT_EQ(failed.outcome, NALLOC_SMALL_SLAB_FAILED);
  EXPECT_EQ(failed.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_GT(failing.commit_calls, 0U);
  EXPECT_EQ(output.value, 123U);

  nalloc_page_id recovered = nalloc_page_id_invalid();
  ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, backend_, size_class,
                                     0U, &recovered)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(recovered.value, record->slab_pages);
  EXPECT_TRUE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, recovered));
}

} // namespace
