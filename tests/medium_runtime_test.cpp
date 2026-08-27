#include <array>
#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/medium_runtime.h"
#include "nalloc/internal/small_runtime.h"

namespace {

constexpr std::uint32_t medium_group_count = 2U;
constexpr std::uint16_t medium_slot_count = 8U;

struct FailingCommitBackend {
  const nalloc_vm_backend *inner{};
  std::size_t calls{};
  std::size_t fail_on{};
};

nalloc_vm_status fail_selected_commit(void *raw_context, std::uintptr_t address,
                                      std::size_t bytes) {
  auto *const context = static_cast<FailingCommitBackend *>(raw_context);
  if (context == nullptr || context->inner == nullptr) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  if (context->calls++ == context->fail_on) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  return context->inner->commit(context->inner->context, address, bytes);
}

class MediumRuntimePlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_node_pool_bootstrap(
            backend_, &layout_, {0U, medium_group_count, 0U, medium_slot_count},
            &pool_)
                .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const std::uint16_t slots = nalloc_size_class_slot_count(
          nalloc_size_class_record_for(nalloc_class_id_make(value)));
      density_[value] = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U),
                         false, 0U};
    }
    small_runtime_ = {&layout_, &pool_, backend_, density_.data(),
                      nullptr,  2U,     0U};
    medium_runtime_ = {&layout_, &pool_, backend_, 2U, 0U};
    ready_ = nalloc_thread_initialize(&owner_) &&
             nalloc_medium_runtime_is_canonical(&medium_runtime_);
  }

  void TearDown() override {
    if (owner_.state == NALLOC_THREAD_REGISTERED) {
      static_cast<void>(nalloc_thread_close(&small_runtime_, &owner_));
    }
    if (nalloc_node_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_node_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_runtime() {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap medium runtime";
    }
    ASSERT_EQ(nalloc_thread_register(&small_runtime_, 0U, &owner_).outcome,
              NALLOC_SMALL_OK);
  }

  nalloc_page_id acquire_empty_chunk() {
    nalloc_node_pool_components components{};
    EXPECT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &components));
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    EXPECT_EQ(nalloc_page_arena_acquire_chunk(
                  &owner_.domain.arena, components.claim_directory,
                  components.claim_groups, components.group_count, &layout_,
                  backend_, 0U, 0U, 2U, &chunk)
                  .outcome,
              NALLOC_PAGE_ARENA_OK);
    return nalloc_page_id_make(chunk.value << NALLOC_CHUNK_PAGE_SHIFT);
  }

  nalloc_medium_runtime failing_runtime(FailingCommitBackend *failure,
                                        nalloc_vm_backend *wrapper) {
    *wrapper = *backend_;
    wrapper->context = failure;
    wrapper->commit = fail_selected_commit;
    return {&layout_, &pool_, wrapper, 2U, 0U};
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  std::array<nalloc_slab_density_policy, NALLOC_SIZE_CLASS_COUNT> density_{};
  nalloc_small_runtime small_runtime_{};
  nalloc_medium_runtime medium_runtime_{};
  nalloc_thread owner_{};
  bool ready_{};
};

TEST(MediumRuntime, FreezesCompactPreparedContextAndRejectsInvalidBoundaries) {
  EXPECT_EQ(sizeof(nalloc_medium_result), 4U);
  EXPECT_EQ(sizeof(nalloc_medium_runtime), NALLOC_MEDIUM_RUNTIME_BYTES);
  EXPECT_EQ(sizeof(nalloc_medium_runtime), sizeof(void *) * 3U + 8U);
  EXPECT_FALSE(nalloc_medium_runtime_is_canonical(nullptr));
  const nalloc_medium_runtime empty{};
  EXPECT_FALSE(nalloc_medium_runtime_is_canonical(&empty));

  nalloc_unit_slab_active active{};
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x7070};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_medium_allocate_prepared_transition(
                nullptr, nullptr, &active, 0U, 0U, 9U, 32769U, &unchanged)
                .outcome,
            NALLOC_MEDIUM_INVALID);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_FALSE(nalloc_medium_prepared_usable_size(nullptr, sentinel, nullptr));
  bool unchanged_live = true;
  EXPECT_EQ(nalloc_medium_reconcile_abandoned(nullptr, nullptr, &unchanged_live)
                .outcome,
            NALLOC_MEDIUM_INVALID);
  EXPECT_TRUE(unchanged_live);
}

TEST_F(MediumRuntimePlatform,
       PreparedPayloadCommitFailurePublishesNoActiveSpan) {
  require_runtime();
  const nalloc_page_id expected = acquire_empty_chunk();
  constexpr std::uint16_t cell_pages = 9U;
  ASSERT_EQ(nalloc_descriptor_span_prepare(&layout_, backend_,
                                           owner_.domain.arena.owner, expected,
                                           NALLOC_CHUNK_PAGES)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  nalloc_unit_slab_plane_records records{};
  ASSERT_EQ(nalloc_unit_slab_plane_prepare(&layout_, backend_, expected,
                                           owner_.domain.arena.owner, &records)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);

  FailingCommitBackend failure{backend_, 0U, 0U};
  nalloc_vm_backend wrapper{};
  nalloc_medium_runtime failing = failing_runtime(&failure, &wrapper);
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x6565};
  std::uintptr_t unchanged = sentinel;
  const nalloc_medium_result result =
      nalloc_medium_allocate_prepared_transition(
          &failing, &owner_.domain, &owner_.medium_active, 0U, 0U, cell_pages,
          layout_.page_size * cell_pages - 1U, &unchanged);
  EXPECT_EQ(result.outcome, NALLOC_MEDIUM_FAILED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(owner_.medium_active.remaining_pages, 0U);

  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor_unchecked(&layout_.geometry, expected);
  // Test deliberately inspects separately mapped descriptor metadata.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  EXPECT_EQ(nalloc_page_descriptor_kind(
                *reinterpret_cast<const nalloc_page_descriptor *>(
                    descriptor_address)),
            NALLOC_PAGE_KIND_QUARANTINED);
}

TEST_F(MediumRuntimePlatform,
       PreparedPlaneCommitFailureQuarantinesUnpublishedEnvelope) {
  require_runtime();
  const nalloc_page_id expected = acquire_empty_chunk();
  constexpr std::uint16_t cell_pages = 9U;
  ASSERT_EQ(nalloc_descriptor_span_prepare(&layout_, backend_,
                                           owner_.domain.arena.owner, expected,
                                           NALLOC_CHUNK_PAGES)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);

  FailingCommitBackend failure{backend_, 0U, 1U};
  nalloc_vm_backend wrapper{};
  nalloc_medium_runtime failing = failing_runtime(&failure, &wrapper);
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x6666};
  std::uintptr_t unchanged = sentinel;
  const nalloc_medium_result result =
      nalloc_medium_allocate_prepared_transition(
          &failing, &owner_.domain, &owner_.medium_active, 0U, 0U, cell_pages,
          layout_.page_size * cell_pages - 1U, &unchanged);
  EXPECT_EQ(result.outcome, NALLOC_MEDIUM_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(owner_.medium_active.remaining_pages, 0U);

  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor_unchecked(&layout_.geometry, expected);
  // Test deliberately inspects separately mapped descriptor metadata.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  EXPECT_EQ(nalloc_page_descriptor_kind(
                *reinterpret_cast<const nalloc_page_descriptor *>(
                    descriptor_address)),
            NALLOC_PAGE_KIND_QUARANTINED);
}

} // namespace
