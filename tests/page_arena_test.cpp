#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/chunk_lifecycle.h"
#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/page_arena.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t group_count = 4U;

struct BlockingInitializer {
  std::atomic_bool entered{false};
  std::atomic_bool proceed{false};
};

struct FailingCommitBackend {
  const nalloc_vm_backend *inner{};
  unsigned int commit_calls{};
  unsigned int failed_commit_call{};
  unsigned int decommit_calls{};
  unsigned int failed_decommit_call{};
  unsigned int advice_calls{};
  nalloc_vm_status advice_status{NALLOC_VM_OK};
  std::uintptr_t advised_address{};
  std::size_t advised_bytes{};
  std::uintptr_t decommitted_address{};
  std::size_t decommitted_bytes{};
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
  if (failing.commit_calls == failing.failed_commit_call) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  return failing.inner->commit(failing.inner->context, address, bytes);
}

nalloc_vm_status forwarding_decommit(void *context, std::uintptr_t address,
                                     std::size_t bytes) {
  auto &failing = *static_cast<FailingCommitBackend *>(context);
  ++failing.decommit_calls;
  failing.decommitted_address = address;
  failing.decommitted_bytes = bytes;
  if (failing.decommit_calls == failing.failed_decommit_call) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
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
  ++failing.advice_calls;
  failing.advised_address = address;
  failing.advised_bytes = bytes;
  return mode == NALLOC_VM_HUGE_PAGE_PREFER ? failing.advice_status
                                            : NALLOC_VM_INVALID_ARGUMENT;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_backend make_failing_backend(FailingCommitBackend &failing) {
  return {&failing,           forwarding_query,    forwarding_reserve,
          failing_commit,     forwarding_decommit, forwarding_discard,
          forwarding_protect, forwarding_release,  recording_huge_advice};
}

struct ModelRun {
  nalloc_page_id page;
  std::uint16_t count;
  std::uint8_t entry;
  std::uint16_t local;
};

std::uint32_t random_next(std::uint32_t &state) {
  state ^= state << 13U;
  state ^= state >> 17U;
  state ^= state << 5U;
  return state;
}

// Model indices/counts deliberately mirror production domain widths.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool model_allocate(
    std::array<std::array<bool, NALLOC_CHUNK_PAGES>, 3U> &available,
    const std::array<nalloc_chunk_id, 3U> &chunks, std::uint8_t start_entry,
    std::uint16_t count, ModelRun *run) {
  for (std::size_t offset = 0U; offset < available.size(); ++offset) {
    const std::uint8_t entry =
        static_cast<std::uint8_t>((start_entry + offset) % available.size());
    std::uint16_t length = 0U;
    for (std::uint16_t page = 0U; page < NALLOC_CHUNK_PAGES; ++page) {
      length =
          available[entry][page] ? static_cast<std::uint16_t>(length + 1U) : 0U;
      if (length == count) {
        const std::uint16_t first =
            static_cast<std::uint16_t>(page + 1U - count);
        for (std::uint16_t local = first;
             local < static_cast<std::uint16_t>(first + count); ++local) {
          available[entry][local] = false;
        }
        *run = {nalloc_page_id_make(
                    (chunks[entry].value << NALLOC_CHUNK_PAGE_SHIFT) + first),
                count, entry, first};
        return true;
      }
    }
  }
  return false;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_status initialize_lifecycle_blocking(void *context,
                                               std::uintptr_t address,
                                               std::size_t bytes) {
  auto &state = *static_cast<BlockingInitializer *>(context);
  state.entered.store(true, std::memory_order_release);
  while (!state.proceed.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  return nalloc_chunk_lifecycle_array_initialize(
             reinterpret_cast<nalloc_chunk_lifecycle_record *>(address),
             bytes / NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES)
             ? NALLOC_VM_OK
             : NALLOC_VM_UNSUPPORTED;
  // NOLINTEND(performance-no-int-to-ptr)
}

nalloc_vm_status initialize_descriptor_blocking(void *context,
                                                std::uintptr_t address,
                                                std::size_t bytes) {
  auto &state = *static_cast<BlockingInitializer *>(context);
  state.entered.store(true, std::memory_order_release);
  while (!state.proceed.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

bool reset_claim_plane() {
  for (std::uint32_t group = 0U; group < group_count; ++group) {
    if (!nalloc_test_chunk_claim_group_reset(
            group, nalloc_chunk_id_make(group * NALLOC_CHUNK_CLAIM_CAPACITY),
            NALLOC_CHUNK_CLAIM_CAPACITY)) {
      return false;
    }
  }
  return nalloc_test_chunk_claim_directory_reset(0U, group_count);
}

class PageArenaPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane()) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
  }

  void TearDown() override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_layout() {
    if (status_ != NALLOC_VM_OK) {
      GTEST_SKIP() << "platform could not reserve guarded G1 geometry";
    }
  }

  nalloc_page_arena_result acquire(nalloc_page_arena *arena,
                                   nalloc_chunk_id *chunk,
                                   std::uint32_t start_group = 0U,
                                   std::uint16_t start_local = 0U) {
    return nalloc_page_arena_acquire_chunk(
        arena, nalloc_test_chunk_claim_directory(),
        nalloc_test_chunk_claim_groups(), group_count, &layout_, backend_,
        start_group, start_local, group_count, chunk);
  }

  nalloc_page_descriptor slab(const nalloc_page_arena &arena,
                              nalloc_page_id first, std::uint8_t flags = 0U) {
    nalloc_page_descriptor descriptor{};
    EXPECT_TRUE(nalloc_page_descriptor_make_slab(
        {arena.owner, nalloc_geometry_page_in_chunk(first),
         nalloc_class_id_make(4U), 4U, flags},
        &descriptor));
    return descriptor;
  }

  nalloc_page_arena_result publish(nalloc_page_arena *arena,
                                   nalloc_page_id first, std::uint16_t count,
                                   nalloc_page_descriptor descriptor,
                                   const nalloc_vm_backend *backend = nullptr) {
    nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_FRESH;
    const nalloc_page_arena_result result =
        nalloc_page_arena_prepare_reserved_range(
            arena, &layout_, backend == nullptr ? backend_ : backend, first,
            count, &state);
    if (result.outcome != NALLOC_PAGE_ARENA_OK) {
      return result;
    }
    return nalloc_page_arena_publish_slot_range(arena, &layout_, first, count,
                                                descriptor);
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_SYSTEM_ERROR};
  nalloc_geometry_layout layout_{};
};

TEST(PageArena, HasCompactPointerFreeOwnerLocalLayout) {
  EXPECT_EQ(sizeof(nalloc_page_arena_entry), 8U);
  EXPECT_EQ(sizeof(nalloc_page_arena), NALLOC_PAGE_ARENA_BYTES);
  EXPECT_EQ(NALLOC_PAGE_ARENA_BYTES, 80U);
  nalloc_page_arena arena{};
  EXPECT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(17))));
  EXPECT_EQ(arena.chunk_count, 0U);
  EXPECT_FALSE(nalloc_chunk_id_is_valid(arena.entries[0].chunk));
}

TEST_F(PageArenaPlatform,
       AcquiresAllocatesReturnsAndRetiresWithoutPayloadAccess) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(21))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  const nalloc_page_arena_result acquired = acquire(&arena, &chunk, 1U, 19U);
  ASSERT_EQ(acquired.outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(acquired.operation_status, NALLOC_VM_OK);
  EXPECT_EQ(chunk.value, NALLOC_CHUNK_CLAIM_CAPACITY + 19U);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));

  nalloc_page_id page = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 7U, &page));
  EXPECT_EQ(nalloc_geometry_chunk_id(page).value, chunk.value);
  EXPECT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, page, 7U));
  EXPECT_FALSE(nalloc_page_arena_try_release_range(&arena, &layout_, page, 7U));

  const nalloc_page_arena_result retired = nalloc_page_arena_retire_empty(
      &arena, 0U, nalloc_test_chunk_claim_directory(),
      nalloc_test_chunk_claim_groups(), group_count, &layout_);
  EXPECT_EQ(retired.outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(arena.chunk_count, 0U);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));

  uintptr_t lifecycle_address = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_try_lifecycle_record(&layout_, chunk,
                                                          &lifecycle_address));
  // NOLINTBEGIN(performance-no-int-to-ptr)
  auto *const lifecycle =
      reinterpret_cast<nalloc_chunk_lifecycle_record *>(lifecycle_address);
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_chunk_lifecycle_snapshot snapshot{};
  ASSERT_TRUE(nalloc_chunk_lifecycle_snapshot_read(lifecycle, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_CHUNK_LIFECYCLE_AVAILABLE);
}

TEST_F(PageArenaPlatform, KeepsAllocationInsideExclusivelyOwnedChunks) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(22))));
  nalloc_chunk_id first = nalloc_chunk_id_invalid();
  nalloc_chunk_id second = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &first).outcome, NALLOC_PAGE_ARENA_OK);
  ASSERT_EQ(acquire(&arena, &second, 0U, 1U).outcome, NALLOC_PAGE_ARENA_OK);

  nalloc_page_id wide_range = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 500U,
                                               &wide_range));
  EXPECT_EQ(nalloc_geometry_chunk_id(wide_range).value, first.value);
  nalloc_page_id next = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 20U, &next));
  EXPECT_EQ(nalloc_geometry_chunk_id(next).value, second.value);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));

  EXPECT_TRUE(
      nalloc_page_arena_try_release_range(&arena, &layout_, wide_range, 500U));
  EXPECT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, next, 20U));
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 1U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 0U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
}

TEST_F(PageArenaPlatform, BoundsOwnedCapacityAndRejectsNonemptyRetirement) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(23))));
  for (std::uint8_t index = 0U; index < NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
       ++index) {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    ASSERT_EQ(acquire(&arena, &chunk, 0U, index).outcome, NALLOC_PAGE_ARENA_OK);
  }
  nalloc_chunk_id extra = nalloc_chunk_id_invalid();
  EXPECT_EQ(acquire(&arena, &extra).outcome, NALLOC_PAGE_ARENA_NO_CAPACITY);

  nalloc_page_id page = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 1U, &page));
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 0U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_UNAVAILABLE);
  EXPECT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, page, 1U));
}

TEST_F(PageArenaPlatform, PublishesAndRetiresSlabDescriptorsExternally) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(27))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);

  nalloc_page_id slab_first = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 8U, &slab_first));
  const nalloc_page_descriptor slab_descriptor = slab(arena, slab_first);
  EXPECT_EQ(publish(&arena, slab_first, 8U, slab_descriptor).outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(arena.described_chunk_mask, 1U);

  nalloc_page_id run_first = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 32U, &run_first));
  const nalloc_page_descriptor run_descriptor = slab(arena, run_first, 7U);
  EXPECT_EQ(publish(&arena, run_first, 32U, run_descriptor).outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));

  uintptr_t descriptor_address = 0U;
  ASSERT_TRUE(nalloc_geometry_try_descriptor(&layout_.geometry, run_first,
                                             &descriptor_address));
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const auto *descriptors =
      reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  for (std::uint16_t page = 0U; page < 32U; ++page) {
    EXPECT_EQ(nalloc_page_descriptor_raw(descriptors[page]),
              nalloc_page_descriptor_raw(run_descriptor));
  }

  EXPECT_TRUE(nalloc_page_arena_try_release_described_range(&arena, &layout_,
                                                            slab_first, 8U));
  EXPECT_TRUE(nalloc_page_arena_try_release_described_range(&arena, &layout_,
                                                            run_first, 32U));
  EXPECT_TRUE(nalloc_descriptor_chunk_is_inactive(&layout_, chunk));
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 0U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
}

TEST_F(PageArenaPlatform,
       AdvisesOneFullyCommittedChunkWithoutAccessingProtectedPayload) {
  require_layout();
  const std::size_t chunk_bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  layout_.huge_page_size = chunk_bytes;
  layout_.vm_capabilities |=
      NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE;

  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(93))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U,
                                               NALLOC_CHUNK_PAGES, &first));
  const std::uintptr_t payload =
      nalloc_geometry_page_address(&layout_.geometry, first);
  ASSERT_EQ(nalloc_vm_commit(backend_, payload, chunk_bytes), NALLOC_VM_OK);
  ASSERT_EQ(publish(&arena, first, NALLOC_CHUNK_PAGES,
                    slab(arena, first, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED))
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, payload, chunk_bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  FailingCommitBackend recording{backend_};
  const nalloc_vm_backend injected = make_failing_backend(recording);
  EXPECT_EQ(
      nalloc_page_arena_advise_huge_if_full(&arena, &layout_, &injected, first),
      NALLOC_VM_OK);
  EXPECT_EQ(recording.advice_calls, 1U);
  EXPECT_EQ(recording.advised_address, payload);
  EXPECT_EQ(recording.advised_bytes, chunk_bytes);
  EXPECT_EQ(
      nalloc_page_arena_advise_huge_if_full(&arena, &layout_, &injected, first),
      NALLOC_VM_OK);
  EXPECT_EQ(recording.advice_calls, 1U);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
}

TEST_F(PageArenaPlatform, HugePageAdviceFailureDoesNotPublishFalseSuccess) {
  require_layout();
  const std::size_t chunk_bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  layout_.huge_page_size = chunk_bytes;
  layout_.vm_capabilities |=
      NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE;

  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(94))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U,
                                               NALLOC_CHUNK_PAGES, &first));
  const std::uintptr_t payload =
      nalloc_geometry_page_address(&layout_.geometry, first);
  ASSERT_EQ(nalloc_vm_commit(backend_, payload, chunk_bytes), NALLOC_VM_OK);
  ASSERT_EQ(publish(&arena, first, NALLOC_CHUNK_PAGES,
                    slab(arena, first, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED))
                .outcome,
            NALLOC_PAGE_ARENA_OK);

  FailingCommitBackend recording{backend_};
  recording.advice_status = NALLOC_VM_SYSTEM_ERROR;
  const nalloc_vm_backend injected = make_failing_backend(recording);
  EXPECT_EQ(
      nalloc_page_arena_advise_huge_if_full(&arena, &layout_, &injected, first),
      NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(recording.advice_calls, 1U);
  recording.advice_status = NALLOC_VM_OK;
  EXPECT_EQ(
      nalloc_page_arena_advise_huge_if_full(&arena, &layout_, &injected, first),
      NALLOC_VM_OK);
  EXPECT_EQ(recording.advice_calls, 2U);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
}

TEST_F(PageArenaPlatform, RetainsAFreeChunkAsBackingBeforePayloadFirstTouch) {
  require_layout();
  const std::size_t chunk_bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  layout_.huge_page_size = chunk_bytes;
  layout_.vm_capabilities |=
      NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE;

  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(98))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  FailingCommitBackend recording{backend_};
  const nalloc_vm_backend injected = make_failing_backend(recording);
  nalloc_page_id first = nalloc_page_id_invalid();

  EXPECT_EQ(nalloc_page_arena_retain_free_chunk(&arena, &layout_, &injected, 0U,
                                                &first)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(recording.commit_calls, 3U);
  EXPECT_EQ(arena.described_chunk_mask, UINT8_C(1));
  EXPECT_EQ(first.value, chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_FRESH;
  ASSERT_TRUE(nalloc_descriptor_span_try_free_state(
      &layout_, first, NALLOC_CHUNK_PAGES, &state));
  EXPECT_EQ(state, NALLOC_DESCRIPTOR_SPAN_RETAINED);

  uintptr_t bitmap_address = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_try_chunk_record(&layout_, chunk,
                                                      &bitmap_address));
  // Test deliberately inspects separately mapped owner metadata.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const auto *const bitmap =
      reinterpret_cast<const nalloc_chunk_page_bitmap *>(bitmap_address);
  // NOLINTEND(performance-no-int-to-ptr)
  EXPECT_EQ(nalloc_chunk_page_bitmap_available(bitmap), NALLOC_CHUNK_PAGES);

  EXPECT_EQ(
      nalloc_page_arena_advise_huge_if_full(&arena, &layout_, &injected, first),
      NALLOC_VM_OK);
  EXPECT_EQ(recording.advice_calls, 1U);
  EXPECT_EQ(nalloc_page_arena_retain_free_chunk(&arena, &layout_, &injected, 0U,
                                                &first)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(recording.commit_calls, 3U);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
}

TEST_F(PageArenaPlatform,
       RetainedChunkCommitFailureQuarantinesTheExactLogicalChunk) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(99))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  FailingCommitBackend failing{backend_, 0U, 3U};
  const nalloc_vm_backend injected = make_failing_backend(failing);
  nalloc_page_id first = nalloc_page_id_invalid();

  const nalloc_page_arena_result retention =
      nalloc_page_arena_retain_free_chunk(&arena, &layout_, &injected, 0U,
                                          &first);
  EXPECT_EQ(retention.outcome, NALLOC_PAGE_ARENA_QUARANTINED);
  EXPECT_EQ(retention.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(failing.commit_calls, 3U);
  EXPECT_FALSE(nalloc_page_id_is_valid(first));
  first = nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  uintptr_t descriptor_address = 0U;
  ASSERT_TRUE(nalloc_geometry_try_descriptor(&layout_.geometry, first,
                                             &descriptor_address));
  // Test deliberately inspects separately mapped descriptor metadata.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const auto descriptor =
      *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor),
            NALLOC_PAGE_KIND_QUARANTINED);
  nalloc_page_id unavailable = nalloc_page_id_invalid();
  EXPECT_FALSE(nalloc_page_arena_allocate_range(
      &arena, &layout_, 0U, NALLOC_CHUNK_PAGES, &unavailable));
}

TEST_F(PageArenaPlatform, RetainingAPartlyAssignedChunkFailsWithoutMutation) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(100))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id assigned = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 1U, &assigned));
  const nalloc_page_arena before = arena;
  nalloc_page_id first = nalloc_page_id_invalid();
  EXPECT_EQ(nalloc_page_arena_retain_free_chunk(&arena, &layout_, backend_, 0U,
                                                &first)
                .outcome,
            NALLOC_PAGE_ARENA_UNAVAILABLE);
  EXPECT_FALSE(nalloc_page_id_is_valid(first));
  EXPECT_EQ(arena.described_chunk_mask, before.described_chunk_mask);
  EXPECT_EQ(arena.isolated_chunk_mask, before.isolated_chunk_mask);
  EXPECT_TRUE(
      nalloc_page_arena_try_release_range(&arena, &layout_, assigned, 1U));
}

TEST_F(PageArenaPlatform,
       AdvisesCommittedIsolatedUnitWithoutDescriptorInterpretation) {
  require_layout();
  const std::size_t chunk_bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  layout_.huge_page_size = chunk_bytes;
  layout_.vm_capabilities |=
      NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE;

  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(96))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  ASSERT_TRUE(nalloc_page_arena_isolate_empty_chunk(&arena, &layout_, 0U));
  nalloc_page_id first = nalloc_page_id_invalid();
  std::uint16_t page_count = 0U;
  std::uint8_t entry = UINT8_MAX;
  ASSERT_TRUE(nalloc_page_arena_allocate_isolated_range(
      &arena, &layout_, 0U, NALLOC_CHUNK_PAGES, &first, &page_count, &entry));
  ASSERT_EQ(page_count, NALLOC_CHUNK_PAGES);
  ASSERT_EQ(entry, 0U);
  const std::uintptr_t payload =
      nalloc_geometry_page_address(&layout_.geometry, first);
  ASSERT_EQ(nalloc_vm_commit(backend_, payload, chunk_bytes), NALLOC_VM_OK);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, payload, chunk_bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  FailingCommitBackend recording{backend_};
  const nalloc_vm_backend injected = make_failing_backend(recording);
  EXPECT_EQ(nalloc_page_arena_advise_huge_isolated_committed(&arena, &layout_,
                                                             &injected, entry),
            NALLOC_VM_OK);
  EXPECT_EQ(recording.advice_calls, 1U);
  EXPECT_EQ(recording.advised_address, payload);
  EXPECT_EQ(recording.advised_bytes, chunk_bytes);
  EXPECT_EQ(nalloc_page_arena_advise_huge_isolated_committed(&arena, &layout_,
                                                             &injected, entry),
            NALLOC_VM_OK);
  EXPECT_EQ(recording.advice_calls, 1U);
  EXPECT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, first,
                                                  NALLOC_CHUNK_PAGES));
  EXPECT_TRUE(nalloc_page_arena_restore_isolated_chunk(&arena, &layout_, 0U));
}

TEST_F(PageArenaPlatform,
       IsolatedChunkFeedsOnlyItsSuballocatorUntilExplicitRestore) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(97))));
  nalloc_chunk_id first_chunk = nalloc_chunk_id_invalid();
  nalloc_chunk_id second_chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &first_chunk).outcome, NALLOC_PAGE_ARENA_OK);
  ASSERT_EQ(acquire(&arena, &second_chunk).outcome, NALLOC_PAGE_ARENA_OK);
  ASSERT_TRUE(nalloc_page_arena_isolate_empty_chunk(&arena, &layout_, 0U));

  nalloc_page_id ordinary = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 1U, &ordinary));
  EXPECT_EQ(nalloc_geometry_chunk_id(ordinary).value, second_chunk.value);

  nalloc_page_id isolated = nalloc_page_id_invalid();
  std::uint16_t isolated_count = 0U;
  std::uint8_t isolated_entry = UINT8_MAX;
  ASSERT_TRUE(nalloc_page_arena_allocate_isolated_range(
      &arena, &layout_, 0U, 3U, &isolated, &isolated_count, &isolated_entry));
  EXPECT_EQ(nalloc_geometry_chunk_id(isolated).value, first_chunk.value);
  EXPECT_EQ(isolated_count, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(isolated_entry, 0U);
  EXPECT_FALSE(nalloc_page_arena_restore_isolated_chunk(&arena, &layout_, 0U));

  ASSERT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, isolated,
                                                  isolated_count));
  ASSERT_TRUE(nalloc_page_arena_restore_isolated_chunk(&arena, &layout_, 0U));
  nalloc_page_id restored = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 1U, &restored));
  EXPECT_EQ(nalloc_geometry_chunk_id(restored).value, first_chunk.value);
  EXPECT_TRUE(
      nalloc_page_arena_try_release_range(&arena, &layout_, restored, 1U));
  EXPECT_TRUE(
      nalloc_page_arena_try_release_range(&arena, &layout_, ordinary, 1U));
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
}

TEST_F(PageArenaPlatform, EmptyRetirementRequiresDescriptorsToDisappearFirst) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(28))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 4U, &first));
  ASSERT_EQ(publish(&arena, first, 4U, slab(arena, first)).outcome,
            NALLOC_PAGE_ARENA_OK);

  ASSERT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, first, 4U));
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 0U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_UNAVAILABLE);

  nalloc_page_id reserved_again = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 4U,
                                               &reserved_again));
  ASSERT_EQ(reserved_again.value, first.value);
  ASSERT_TRUE(nalloc_page_arena_try_release_described_range(
      &arena, &layout_, reserved_again, 4U));
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 0U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
}

TEST_F(PageArenaPlatform,
       ReclaimsProtectedRetainedChunkAndRestoresFreshSelection) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(95))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U,
                                               NALLOC_CHUNK_PAGES, &first));
  const std::size_t bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  const std::uintptr_t payload =
      nalloc_geometry_page_address(&layout_.geometry, first);
  ASSERT_EQ(nalloc_vm_commit(backend_, payload, bytes), NALLOC_VM_OK);
  ASSERT_EQ(publish(&arena, first, NALLOC_CHUNK_PAGES,
                    slab(arena, first, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED))
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  ASSERT_TRUE(nalloc_page_arena_try_release_described_range(
      &arena, &layout_, first, NALLOC_CHUNK_PAGES));

  std::uintptr_t bitmap_address = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_try_chunk_record(&layout_, chunk,
                                                      &bitmap_address));
  // The owned chunk lifecycle proves this external bitmap accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  auto *const bitmap =
      reinterpret_cast<nalloc_chunk_page_bitmap *>(bitmap_address);
  // NOLINTEND(performance-no-int-to-ptr)
  bitmap->huge_page_advised = 1U;
  ASSERT_EQ(nalloc_vm_protect(backend_, payload, bytes, NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  FailingCommitBackend recording{backend_};
  const nalloc_vm_backend injected = make_failing_backend(recording);
  const nalloc_page_arena_result reclaimed =
      nalloc_page_arena_reclaim_retained_range(&arena, &layout_, &injected,
                                               first, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(reclaimed.outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(reclaimed.operation_status, NALLOC_VM_OK);
  EXPECT_EQ(recording.decommit_calls, 1U);
  EXPECT_EQ(recording.decommitted_address, payload);
  EXPECT_EQ(recording.decommitted_bytes, bytes);
  EXPECT_EQ(bitmap->huge_page_advised, 0U);
  EXPECT_TRUE(nalloc_descriptor_chunk_is_unused(&layout_, chunk));
  EXPECT_EQ(nalloc_chunk_page_bitmap_available(bitmap), NALLOC_CHUNK_PAGES);

  nalloc_page_id selected = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U,
                                               NALLOC_CHUNK_PAGES, &selected));
  EXPECT_EQ(selected.value, first.value);
  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_RETAINED;
  EXPECT_EQ(nalloc_page_arena_prepare_reserved_range(&arena, &layout_, backend_,
                                                     selected,
                                                     NALLOC_CHUNK_PAGES, &state)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(state, NALLOC_DESCRIPTOR_SPAN_FRESH);
  EXPECT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, selected,
                                                  NALLOC_CHUNK_PAGES));
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
}

TEST_F(PageArenaPlatform,
       FailedRetainedReclamationQuarantinesExactLogicalClaim) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(96))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id first = nalloc_page_id_invalid();
  constexpr std::uint16_t page_count = 8U;
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U, page_count,
                                               &first));
  const std::size_t bytes = layout_.page_size * page_count;
  const std::uintptr_t payload =
      nalloc_geometry_page_address(&layout_.geometry, first);
  ASSERT_EQ(nalloc_vm_commit(backend_, payload, bytes), NALLOC_VM_OK);
  ASSERT_EQ(publish(&arena, first, page_count,
                    slab(arena, first, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED))
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  ASSERT_TRUE(nalloc_page_arena_try_release_described_range(&arena, &layout_,
                                                            first, page_count));

  FailingCommitBackend failing{backend_, 0U, 0U, 0U, 1U};
  const nalloc_vm_backend injected = make_failing_backend(failing);
  const nalloc_page_arena_result reclaimed =
      nalloc_page_arena_reclaim_retained_range(&arena, &layout_, &injected,
                                               first, page_count);
  EXPECT_EQ(reclaimed.outcome, NALLOC_PAGE_ARENA_QUARANTINED);
  EXPECT_EQ(reclaimed.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(failing.decommit_calls, 1U);

  std::uintptr_t descriptor_address = 0U;
  ASSERT_TRUE(nalloc_geometry_try_descriptor(&layout_.geometry, first,
                                             &descriptor_address));
  // The described-entry bit proves this descriptor page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const auto *const descriptors =
      reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  for (std::uint16_t page = 0U; page < page_count; ++page) {
    EXPECT_EQ(nalloc_page_descriptor_kind(descriptors[page]),
              NALLOC_PAGE_KIND_QUARANTINED);
  }
  nalloc_page_id next = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U, page_count,
                                               &next));
  EXPECT_EQ(next.value, first.value + page_count);
  EXPECT_TRUE(
      nalloc_page_arena_try_release_range(&arena, &layout_, next, page_count));
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
}

TEST_F(PageArenaPlatform, ReclamationRejectsFreshOrBusyRunsWithoutVmWork) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(97))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 2U, &first));
  ASSERT_EQ(publish(&arena, first, 2U, slab(arena, first)).outcome,
            NALLOC_PAGE_ARENA_OK);
  ASSERT_TRUE(nalloc_page_arena_try_release_described_range(&arena, &layout_,
                                                            first, 2U));

  FailingCommitBackend recording{backend_};
  const nalloc_vm_backend injected = make_failing_backend(recording);
  EXPECT_EQ(nalloc_page_arena_reclaim_retained_range(&arena, &layout_,
                                                     &injected, first, 2U)
                .outcome,
            NALLOC_PAGE_ARENA_UNAVAILABLE);
  EXPECT_EQ(recording.decommit_calls, 0U);
  ASSERT_TRUE(nalloc_page_arena_try_claim_range(&arena, &layout_, first, 2U));
  EXPECT_EQ(nalloc_page_arena_reclaim_retained_range(&arena, &layout_,
                                                     &injected, first, 2U)
                .outcome,
            NALLOC_PAGE_ARENA_UNAVAILABLE);
  EXPECT_EQ(recording.decommit_calls, 0U);
  EXPECT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, first, 2U));
}

TEST_F(PageArenaPlatform,
       StalledDescriptorInitializerReturnsReservationAndDoesNotBlockOthers) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(29))));
  nalloc_chunk_id first_chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &first_chunk).outcome, NALLOC_PAGE_ARENA_OK);
  const auto chunks_per_descriptor_page = static_cast<std::uint16_t>(
      layout_.page_size / (NALLOC_CHUNK_PAGES * NALLOC_DESCRIPTOR_BYTES));
  nalloc_chunk_id independent_chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &independent_chunk, 0U, chunks_per_descriptor_page)
                .outcome,
            NALLOC_PAGE_ARENA_OK);

  nalloc_page_id blocked_page = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 6U,
                                               &blocked_page));
  uintptr_t descriptor_address = 0U;
  ASSERT_TRUE(nalloc_geometry_try_descriptor(&layout_.geometry, blocked_page,
                                             &descriptor_address));
  BlockingInitializer blocker{};
  nalloc_metadata_transaction_result blocked_result{};
  std::thread blocked([&] {
    blocked_result = nalloc_metadata_page_ensure(
        &layout_, NALLOC_GEOMETRY_REGION_DESCRIPTOR, descriptor_address,
        nalloc_owner_token_make(UINT32_C(91)), backend_,
        initialize_descriptor_blocking, &blocker);
  });
  while (!blocker.entered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  nalloc_descriptor_span_free_state blocked_state =
      NALLOC_DESCRIPTOR_SPAN_FRESH;
  EXPECT_EQ(nalloc_page_arena_prepare_reserved_range(
                &arena, &layout_, backend_, blocked_page, 6U, &blocked_state)
                .outcome,
            NALLOC_PAGE_ARENA_SKIPPED);
  ASSERT_TRUE(
      nalloc_page_arena_try_release_range(&arena, &layout_, blocked_page, 6U));
  nalloc_page_id returned_page = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 6U,
                                               &returned_page));
  EXPECT_EQ(returned_page.value, blocked_page.value);

  nalloc_page_id independent_page = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_range(&arena, &layout_, 1U, 5U,
                                               &independent_page));
  ASSERT_EQ(nalloc_geometry_chunk_id(independent_page).value,
            independent_chunk.value);
  EXPECT_EQ(publish(&arena, independent_page, 5U, slab(arena, independent_page))
                .outcome,
            NALLOC_PAGE_ARENA_OK);

  blocker.proceed.store(true, std::memory_order_release);
  blocked.join();
  ASSERT_EQ(blocked_result.outcome, NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(
      publish(&arena, returned_page, 6U, slab(arena, returned_page)).outcome,
      NALLOC_PAGE_ARENA_OK);
  EXPECT_TRUE(nalloc_page_arena_try_release_described_range(&arena, &layout_,
                                                            returned_page, 6U));
  EXPECT_TRUE(nalloc_page_arena_try_release_described_range(
      &arena, &layout_, independent_page, 5U));
}

TEST_F(PageArenaPlatform, DescriptorStateCommitFailureRetainsLogicalRun) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(30))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 3U, &first));

  FailingCommitBackend failing{backend_, 0U, 1U};
  const nalloc_vm_backend injected = make_failing_backend(failing);
  const nalloc_page_arena_result result =
      publish(&arena, first, 3U, slab(arena, first), &injected);
  EXPECT_EQ(result.outcome, NALLOC_PAGE_ARENA_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(arena.described_chunk_mask, 0U);
  nalloc_page_id returned = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 3U, &returned));
  EXPECT_EQ(returned.value, first.value + 3U);
  EXPECT_TRUE(
      nalloc_page_arena_try_release_range(&arena, &layout_, returned, 3U));
}

TEST_F(PageArenaPlatform, DescriptorTargetCommitFailureRetainsLogicalRun) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(31))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  nalloc_page_id first = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 9U, &first));

  FailingCommitBackend failing{backend_, 0U, 2U};
  const nalloc_vm_backend injected = make_failing_backend(failing);
  const nalloc_page_arena_result result =
      publish(&arena, first, 9U, slab(arena, first), &injected);
  EXPECT_EQ(result.outcome, NALLOC_PAGE_ARENA_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(failing.commit_calls, 2U);
  EXPECT_EQ(arena.described_chunk_mask, 0U);
  nalloc_page_id returned = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 0U, 9U, &returned));
  EXPECT_EQ(returned.value, first.value + 9U);
  EXPECT_TRUE(
      nalloc_page_arena_try_release_range(&arena, &layout_, returned, 9U));
}

TEST_F(PageArenaPlatform, DescriptorMaskFollowsCompactedArenaEntry) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(32))));
  nalloc_chunk_id first_chunk = nalloc_chunk_id_invalid();
  nalloc_chunk_id second_chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &first_chunk).outcome, NALLOC_PAGE_ARENA_OK);
  ASSERT_EQ(acquire(&arena, &second_chunk, 0U, 1U).outcome,
            NALLOC_PAGE_ARENA_OK);
  nalloc_page_id page = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_range(&arena, &layout_, 1U, 2U, &page));
  ASSERT_EQ(publish(&arena, page, 2U, slab(arena, page)).outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(arena.described_chunk_mask, 2U);

  ASSERT_EQ(nalloc_page_arena_retire_empty(
                &arena, 0U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  ASSERT_EQ(arena.chunk_count, 1U);
  EXPECT_EQ(arena.entries[0].chunk.value, second_chunk.value);
  EXPECT_EQ(arena.described_chunk_mask, 1U);
  EXPECT_TRUE(nalloc_page_arena_try_release_described_range(&arena, &layout_,
                                                            page, 2U));
}

TEST_F(PageArenaPlatform, MatchesRandomDescribedRangeModel) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(33))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &chunk).outcome, NALLOC_PAGE_ARENA_OK);
  std::array<bool, NALLOC_CHUNK_PAGES> available{};
  available.fill(true);
  std::vector<ModelRun> live;
  std::uint32_t random = UINT32_C(0x1db4c7a9);
  for (std::size_t operation = 0U; operation < 5000U; ++operation) {
    const bool allocate =
        live.empty() || (random_next(random) & UINT32_C(3)) != 0U;
    if (allocate) {
      const std::uint16_t count =
          static_cast<std::uint16_t>(1U + random_next(random) % UINT32_C(32));
      std::uint16_t expected = NALLOC_CHUNK_PAGES;
      std::uint16_t length = 0U;
      for (std::uint16_t page = 0U; page < NALLOC_CHUNK_PAGES; ++page) {
        length = available[page] ? static_cast<std::uint16_t>(length + 1U) : 0U;
        if (length == count) {
          expected = static_cast<std::uint16_t>(page + 1U - count);
          break;
        }
      }
      nalloc_page_id first = nalloc_page_id_invalid();
      const bool allocated =
          nalloc_page_arena_allocate_range(&arena, &layout_, 0U, count, &first);
      ASSERT_EQ(allocated, expected != NALLOC_CHUNK_PAGES);
      if (allocated) {
        EXPECT_EQ(nalloc_geometry_page_in_chunk(first).value, expected);
        ASSERT_EQ(publish(&arena, first, count,
                          slab(arena, first,
                               static_cast<std::uint8_t>(random & UINT32_C(7))))
                      .outcome,
                  NALLOC_PAGE_ARENA_OK);
        for (std::uint16_t page = expected;
             page < static_cast<std::uint16_t>(expected + count); ++page) {
          ASSERT_TRUE(available[page]);
          available[page] = false;
        }
        live.push_back({first, count, 0U, expected});
      }
    } else {
      const std::size_t selected = random_next(random) % live.size();
      const ModelRun run = live[selected];
      ASSERT_TRUE(nalloc_page_arena_try_release_described_range(
          &arena, &layout_, run.page, run.count));
      for (std::uint16_t page = run.local;
           page < static_cast<std::uint16_t>(run.local + run.count); ++page) {
        ASSERT_FALSE(available[page]);
        available[page] = true;
      }
      live[selected] = live.back();
      live.pop_back();
    }
    if ((operation & 63U) == 0U) {
      ASSERT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
    }
  }
  for (const ModelRun run : live) {
    ASSERT_TRUE(nalloc_page_arena_try_release_described_range(
        &arena, &layout_, run.page, run.count));
  }
  EXPECT_TRUE(nalloc_descriptor_chunk_is_inactive(&layout_, chunk));
}

TEST_F(PageArenaPlatform, RejectsIncompleteBackendBeforeConsumingClaim) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(26))));
  nalloc_vm_backend incomplete = *backend_;
  incomplete.commit = nullptr;
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  EXPECT_EQ(nalloc_page_arena_acquire_chunk(
                &arena, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_,
                &incomplete, 0U, 7U, group_count, &chunk)
                .outcome,
            NALLOC_PAGE_ARENA_INVALID);
  EXPECT_EQ(arena.chunk_count, 0U);
  ASSERT_EQ(acquire(&arena, &chunk, 0U, 7U).outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(chunk.value, 7U);
}

TEST_F(PageArenaPlatform,
       SkipsStalledMetadataOwnerAndProgressesOnIndependentPage) {
  require_layout();
  uintptr_t lifecycle_zero = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_try_lifecycle_record(
      &layout_, nalloc_chunk_id_make(0U), &lifecycle_zero));
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(24))));
  BlockingInitializer blocker{};
  nalloc_metadata_transaction_result blocked_result{};
  std::thread blocked([&] {
    blocked_result = nalloc_metadata_page_ensure(
        &layout_, NALLOC_GEOMETRY_REGION_LIFECYCLE, lifecycle_zero,
        nalloc_owner_token_make(UINT32_C(90)), backend_,
        initialize_lifecycle_blocking, &blocker);
  });
  while (!blocker.entered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  nalloc_chunk_id skipped = nalloc_chunk_id_invalid();
  EXPECT_EQ(acquire(&arena, &skipped, 0U, 1U).outcome,
            NALLOC_PAGE_ARENA_SKIPPED);
  EXPECT_EQ(arena.chunk_count, 0U);

  nalloc_chunk_id independent = nalloc_chunk_id_invalid();
  EXPECT_EQ(acquire(&arena, &independent, 2U, 0U).outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(independent.value, 512U);

  blocker.proceed.store(true, std::memory_order_release);
  blocked.join();
  EXPECT_EQ(blocked_result.outcome, NALLOC_METADATA_TRANSACTION_READY);

  nalloc_chunk_id retried = nalloc_chunk_id_invalid();
  EXPECT_EQ(acquire(&arena, &retried, 0U, 1U).outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(retried.value, 1U);
}

TEST_F(PageArenaPlatform, MatchesRandomBoundedOwnerLocalRunModel) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(25))));
  std::array<nalloc_chunk_id, 3U> chunks{};
  for (std::size_t entry = 0U; entry < chunks.size(); ++entry) {
    ASSERT_EQ(
        acquire(&arena, &chunks[entry], 0U, static_cast<std::uint16_t>(entry))
            .outcome,
        NALLOC_PAGE_ARENA_OK);
  }
  std::array<std::array<bool, NALLOC_CHUNK_PAGES>, 3U> available{};
  for (auto &chunk : available) {
    chunk.fill(true);
  }
  std::vector<ModelRun> live;
  live.reserve(256U);
  std::uint32_t random = UINT32_C(0x7843a2d1);
  for (std::size_t operation = 0U; operation < 20000U; ++operation) {
    const bool allocate =
        live.empty() || (random_next(random) & UINT32_C(3)) != 0U;
    if (allocate) {
      const std::uint8_t start =
          static_cast<std::uint8_t>(random_next(random) % available.size());
      const std::uint16_t count =
          static_cast<std::uint16_t>(1U + random_next(random) % UINT32_C(64));
      ModelRun expected{};
      const bool model =
          model_allocate(available, chunks, start, count, &expected);
      nalloc_page_id page = nalloc_page_id_invalid();
      const bool actual = nalloc_page_arena_allocate_range(&arena, &layout_,
                                                           start, count, &page);
      ASSERT_EQ(actual, model);
      if (actual) {
        EXPECT_EQ(page.value, expected.page.value);
        live.push_back(expected);
      }
    } else {
      const std::size_t selected = random_next(random) % live.size();
      const ModelRun run = live[selected];
      ASSERT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_,
                                                      run.page, run.count));
      for (std::uint16_t page = run.local;
           page < static_cast<std::uint16_t>(run.local + run.count); ++page) {
        ASSERT_FALSE(available[run.entry][page]);
        available[run.entry][page] = true;
      }
      live[selected] = live.back();
      live.pop_back();
    }
    ASSERT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
  }
  for (const ModelRun run : live) {
    ASSERT_TRUE(nalloc_page_arena_try_release_range(&arena, &layout_, run.page,
                                                    run.count));
  }
}

TEST(PageArena, RejectsInvalidOwnerAndOperations) {
  nalloc_page_arena arena{};
  nalloc_geometry_layout layout{};
  EXPECT_FALSE(
      nalloc_page_arena_initialize(&arena, nalloc_owner_token_invalid()));
  EXPECT_FALSE(
      nalloc_page_arena_allocate_range(&arena, &layout, 0U, 1U, nullptr));
  EXPECT_FALSE(nalloc_page_arena_try_release_range(
      &arena, &layout, nalloc_page_id_invalid(), 1U));
}

} // namespace
