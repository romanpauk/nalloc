#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/returned_run.h"
#include "test-support/chunk_claim_groups.h"
#include "test-support/run_head_records.h"

namespace {

constexpr std::uint32_t group_count = 4U;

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

struct RunResolver {
  std::uint32_t call_count{};
  std::uint32_t fail_after{UINT32_MAX};
};

enum class PayloadShape : std::uint8_t { canonical, impossible };

bool resolve_run(void *raw_context, nalloc_page_id page,
                 nalloc_run_head_record **record) {
  auto *const context = static_cast<RunResolver *>(raw_context);
  if (context == nullptr || record == nullptr ||
      context->call_count == context->fail_after) {
    return false;
  }
  ++context->call_count;
  *record = nalloc_test_run_head_record(page.value);
  return *record != nullptr;
}

class ReturnedRunPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_test_run_head_record_range_reset(
            0U, NALLOC_TEST_RUN_HEAD_RECORD_COUNT)) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
    if (status_ == NALLOC_VM_OK) {
      initialized_ = nalloc_page_arena_initialize(&arena_, owner_);
    }
  }

  void TearDown() override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_layout() {
    if (status_ != NALLOC_VM_OK || !initialized_) {
      GTEST_SKIP() << "platform could not reserve guarded G1 geometry";
    }
  }

  void acquire_chunks(std::uint8_t count) {
    for (std::uint8_t index = 0U; index < count; ++index) {
      nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
      ASSERT_EQ(nalloc_page_arena_acquire_chunk(
                    &arena_, nalloc_test_chunk_claim_directory(),
                    nalloc_test_chunk_claim_groups(), group_count, &layout_,
                    backend_, 0U, 0U, group_count, &chunk)
                    .outcome,
                NALLOC_PAGE_ARENA_OK);
      ASSERT_EQ(chunk.value, index);
    }
  }

  nalloc_page_id
  publish_run(nalloc_page_id next,
              PayloadShape payload_shape = PayloadShape::canonical) {
    return publish_run_pages(next, NALLOC_RUN_HEAD_MIN_PAGES, payload_shape);
  }

  nalloc_page_id
  publish_run_pages(nalloc_page_id next, std::uint16_t page_count,
                    PayloadShape payload_shape = PayloadShape::canonical) {
    nalloc_page_id page = nalloc_page_id_invalid();
    EXPECT_TRUE(nalloc_page_arena_allocate_run(&arena_, &layout_, 0U,
                                               page_count, &page));
    nalloc_page_descriptor descriptor{};
    EXPECT_TRUE(nalloc_page_descriptor_make_page_run({page, page_count, 0U},
                                                     &descriptor));
    EXPECT_EQ(nalloc_page_arena_publish_reserved_run(
                  &arena_, &layout_, backend_, page, page_count, descriptor)
                  .outcome,
              NALLOC_PAGE_ARENA_OK);
    nalloc_run_head_record *const record =
        nalloc_test_run_head_record(page.value);
    EXPECT_NE(record, nullptr);
    const std::size_t span_bytes = layout_.page_size * page_count;
    EXPECT_LE(span_bytes, UINT32_MAX);
    const bool impossible_payload_shape =
        payload_shape == PayloadShape::impossible;
    const std::uint32_t usable_size =
        impossible_payload_shape ? UINT32_MAX
                                 : static_cast<std::uint32_t>(span_bytes);
    const std::uint16_t returned_offset =
        impossible_payload_shape ? UINT16_C(1) : UINT16_C(0);
    nalloc_run_head_stamp stamp{};
    EXPECT_EQ(nalloc_run_head_activate(
                  record, owner_,
                  {usable_size, page_count, returned_offset, 0U,
                   static_cast<std::uint8_t>(layout_.geometry.page_shift),
                   NALLOC_RUN_HEAD_FLAG_COMMITTED},
                  &stamp),
              NALLOC_RUN_HEAD_OK);
    EXPECT_EQ(nalloc_run_head_begin_return(record, stamp), NALLOC_RUN_HEAD_OK);
    EXPECT_EQ(nalloc_run_head_publish_returned(record, stamp, next),
              NALLOC_RUN_HEAD_OK);
    return page;
  }

  nalloc_returned_run_result reclaim(nalloc_page_id head,
                                     RunResolver *resolver) {
    return nalloc_returned_run_reclaim_chain(&arena_, &layout_,
                                             {resolve_run, resolver}, head);
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_SYSTEM_ERROR};
  nalloc_geometry_layout layout_{};
  const nalloc_owner_token owner_{nalloc_owner_token_make(UINT32_C(17))};
  nalloc_page_arena arena_{};
  bool initialized_{};
};

TEST_F(ReturnedRunPlatform, ReclaimsCompleteMetadataOnlyChain) {
  require_layout();
  acquire_chunks(1U);
  nalloc_page_id head = nalloc_page_id_invalid();
  nalloc_page_id pages[3]{};
  for (std::uint8_t index = 0U; index < 3U; ++index) {
    pages[index] = publish_run(head);
    head = pages[index];
  }

  RunResolver resolver{};
  const nalloc_returned_run_result result = reclaim(head, &resolver);
  EXPECT_EQ(result.outcome, NALLOC_RETURNED_RUN_OK);
  EXPECT_EQ(result.reclaimed_count, 3U);
  for (nalloc_page_id page : pages) {
    nalloc_run_head_snapshot snapshot{};
    ASSERT_TRUE(nalloc_run_head_snapshot_read(
        nalloc_test_run_head_record(page.value), &snapshot));
    EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_AVAILABLE);
  }
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));
}

TEST_F(ReturnedRunPlatform, EmptyChainRequiresNoMetadataResolution) {
  require_layout();
  RunResolver resolver{};
  const nalloc_returned_run_result result =
      reclaim(nalloc_page_id_invalid(), &resolver);
  EXPECT_EQ(result.outcome, NALLOC_RETURNED_RUN_OK);
  EXPECT_EQ(result.reclaimed_count, 0U);
  EXPECT_EQ(resolver.call_count, 0U);
}

TEST_F(ReturnedRunPlatform, ReclaimsRepresentativeThirtyTwoPageRun) {
  require_layout();
  acquire_chunks(1U);
  const nalloc_page_id page =
      publish_run_pages(nalloc_page_id_invalid(), UINT16_C(32));
  RunResolver resolver{};
  const nalloc_returned_run_result result = reclaim(page, &resolver);
  EXPECT_EQ(result.outcome, NALLOC_RETURNED_RUN_OK);
  EXPECT_EQ(result.reclaimed_count, 1U);
  nalloc_page_id reused = nalloc_page_id_invalid();
  EXPECT_TRUE(nalloc_page_arena_allocate_run(&arena_, &layout_, 0U,
                                             UINT16_C(32), &reused));
  EXPECT_EQ(reused.value, page.value);
}

TEST_F(ReturnedRunPlatform, CorruptTailIsRejectedBeforeAnyMutation) {
  require_layout();
  acquire_chunks(1U);
  const nalloc_page_id page =
      publish_run(nalloc_page_id_make(layout_.geometry.page_count));
  RunResolver resolver{};
  const nalloc_returned_run_result result = reclaim(page, &resolver);
  EXPECT_EQ(result.outcome, NALLOC_RETURNED_RUN_CORRUPT);
  EXPECT_EQ(result.reclaimed_count, 0U);
  nalloc_run_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(
      nalloc_test_run_head_record(page.value), &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_RUN_HEAD_RETURNED);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));
}

TEST_F(ReturnedRunPlatform, ImpossibleReturnedPayloadShapeIsRejected) {
  require_layout();
  acquire_chunks(1U);
  const nalloc_page_id page =
      publish_run(nalloc_page_id_invalid(), PayloadShape::impossible);
  RunResolver resolver{};
  const nalloc_returned_run_result result = reclaim(page, &resolver);
  EXPECT_EQ(result.outcome, NALLOC_RETURNED_RUN_CORRUPT);
  EXPECT_EQ(result.reclaimed_count, 0U);
}

TEST_F(ReturnedRunPlatform, CycleIsBoundedAndRejectedWithoutMutation) {
  require_layout();
  acquire_chunks(1U);
  const nalloc_page_id first = publish_run(nalloc_page_id_invalid());
  const nalloc_page_id second = publish_run(first);
  nalloc_run_head_record *const first_record =
      nalloc_test_run_head_record(first.value);
  nalloc_run_head_snapshot first_snapshot{};
  ASSERT_TRUE(nalloc_run_head_snapshot_read(first_record, &first_snapshot));
  ASSERT_TRUE(nalloc_run_head_returned_next_update(
      first_record, {first_snapshot.owner, first_snapshot.generation}, second));

  RunResolver resolver{};
  const nalloc_returned_run_result result = reclaim(second, &resolver);
  EXPECT_EQ(result.outcome, NALLOC_RETURNED_RUN_CORRUPT);
  EXPECT_EQ(result.reclaimed_count, 0U);
  EXPECT_EQ(resolver.call_count, NALLOC_RETURNED_RUN_CHAIN_CAPACITY);
}

TEST_F(ReturnedRunPlatform, ResolverFailureDuringSecondPassQuarantinesChain) {
  require_layout();
  acquire_chunks(1U);
  const nalloc_page_id page = publish_run(nalloc_page_id_invalid());
  RunResolver resolver{};
  resolver.fail_after = 1U;
  const nalloc_returned_run_result result = reclaim(page, &resolver);
  EXPECT_EQ(result.outcome, NALLOC_RETURNED_RUN_QUARANTINED);
  EXPECT_EQ(result.reclaimed_count, 0U);
}

TEST_F(ReturnedRunPlatform, ReclaimsMaximumArenaCapacity) {
  require_layout();
  acquire_chunks(NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
  nalloc_page_id head = nalloc_page_id_invalid();
  for (std::uint16_t index = 0U; index < NALLOC_RETURNED_RUN_CHAIN_CAPACITY;
       ++index) {
    const nalloc_page_id page = publish_run(head);
    ASSERT_EQ(page.value, static_cast<std::uint32_t>(index) * 2U);
    head = page;
  }

  RunResolver resolver{};
  const nalloc_returned_run_result result = reclaim(head, &resolver);
  EXPECT_EQ(result.outcome, NALLOC_RETURNED_RUN_OK);
  EXPECT_EQ(result.reclaimed_count, NALLOC_RETURNED_RUN_CHAIN_CAPACITY);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));
}

TEST_F(ReturnedRunPlatform, RejectsInvalidSourceAndOwnerMismatch) {
  require_layout();
  acquire_chunks(1U);
  const nalloc_page_id page = publish_run(nalloc_page_id_invalid());
  EXPECT_EQ(nalloc_returned_run_reclaim_chain(&arena_, &layout_,
                                              {nullptr, nullptr}, page)
                .outcome,
            NALLOC_RETURNED_RUN_INVALID);
  arena_.owner = nalloc_owner_token_make(UINT32_C(99));
  RunResolver resolver{};
  EXPECT_EQ(reclaim(page, &resolver).outcome, NALLOC_RETURNED_RUN_CORRUPT);
}

} // namespace
