#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/retention_policy.h"
#include "test-support/chunk_claim_groups.h"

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

struct RecordingBackend {
  const nalloc_vm_backend *inner{};
  unsigned int decommit_calls{};
  unsigned int failed_decommit_call{};
  std::uintptr_t decommitted_address{};
  std::size_t decommitted_bytes{};
};

nalloc_vm_status recording_query(void *context, nalloc_vm_info *info) {
  auto &recording = *static_cast<RecordingBackend *>(context);
  return recording.inner->query(recording.inner->context, info);
}

nalloc_vm_status recording_reserve(void *context, std::size_t bytes,
                                   std::size_t alignment,
                                   nalloc_vm_region *region) {
  auto &recording = *static_cast<RecordingBackend *>(context);
  return recording.inner->reserve(recording.inner->context, bytes, alignment,
                                  region);
}

nalloc_vm_status recording_commit(void *context, std::uintptr_t address,
                                  std::size_t bytes) {
  auto &recording = *static_cast<RecordingBackend *>(context);
  return recording.inner->commit(recording.inner->context, address, bytes);
}

nalloc_vm_status recording_decommit(void *context, std::uintptr_t address,
                                    std::size_t bytes) {
  auto &recording = *static_cast<RecordingBackend *>(context);
  ++recording.decommit_calls;
  recording.decommitted_address = address;
  recording.decommitted_bytes = bytes;
  if (recording.decommit_calls == recording.failed_decommit_call) {
    return NALLOC_VM_OUT_OF_MEMORY;
  }
  return recording.inner->decommit(recording.inner->context, address, bytes);
}

nalloc_vm_status recording_discard(void *context, std::uintptr_t address,
                                   std::size_t bytes) {
  auto &recording = *static_cast<RecordingBackend *>(context);
  return recording.inner->discard(recording.inner->context, address, bytes);
}

nalloc_vm_status recording_protect(void *context, std::uintptr_t address,
                                   std::size_t bytes, nalloc_vm_access access) {
  auto &recording = *static_cast<RecordingBackend *>(context);
  return recording.inner->protect(recording.inner->context, address, bytes,
                                  access);
}

nalloc_vm_status recording_release(void *context, nalloc_vm_region region) {
  auto &recording = *static_cast<RecordingBackend *>(context);
  return recording.inner->release(recording.inner->context, region);
}

nalloc_vm_status recording_advise(void *context, std::uintptr_t address,
                                  std::size_t bytes,
                                  nalloc_vm_huge_page_mode mode) {
  auto &recording = *static_cast<RecordingBackend *>(context);
  return recording.inner->advise_huge(recording.inner->context, address, bytes,
                                      mode);
}

nalloc_vm_backend make_recording_backend(RecordingBackend &recording) {
  return {&recording,        recording_query,    recording_reserve,
          recording_commit,  recording_decommit, recording_discard,
          recording_protect, recording_release,  recording_advise};
}

class RetentionPolicyPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane()) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
    if (status_ == NALLOC_VM_OK) {
      ASSERT_TRUE(nalloc_page_arena_initialize(
          &arena_, nalloc_owner_token_make(UINT32_C(111))));
    }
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

  nalloc_chunk_id acquire(std::uint16_t local) {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    EXPECT_EQ(nalloc_page_arena_acquire_chunk(
                  &arena_, nalloc_test_chunk_claim_directory(),
                  nalloc_test_chunk_claim_groups(), group_count, &layout_,
                  backend_, 0U, local, group_count, &chunk)
                  .outcome,
              NALLOC_PAGE_ARENA_OK);
    return chunk;
  }

  nalloc_page_id chunk_first(nalloc_chunk_id chunk) {
    nalloc_page_id first = nalloc_page_id_invalid();
    EXPECT_TRUE(
        nalloc_geometry_try_chunk_first_page(&layout_.geometry, chunk, &first));
    return first;
  }

  bool retain(nalloc_page_id first, std::uint16_t page_count) {
    std::uintptr_t payload = 0U;
    std::size_t bytes = 0U;
    nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_FRESH;
    return nalloc_page_arena_try_claim_range(&arena_, &layout_, first,
                                             page_count) &&
           nalloc_page_arena_prepare_reserved_range(&arena_, &layout_, backend_,
                                                    first, page_count, &state)
                   .outcome == NALLOC_PAGE_ARENA_OK &&
           nalloc_geometry_try_page_address(&layout_.geometry, first,
                                            &payload) &&
           nalloc_size_try_multiply(layout_.page_size, page_count, &bytes) &&
           nalloc_vm_commit(backend_, payload, bytes) == NALLOC_VM_OK &&
           nalloc_descriptor_span_try_mark_retained(&layout_, first,
                                                    page_count) &&
           nalloc_page_arena_try_release_range(&arena_, &layout_, first,
                                               page_count);
  }

  nalloc_page_kind kind(nalloc_page_id page) {
    std::uintptr_t address = 0U;
    EXPECT_TRUE(
        nalloc_geometry_try_descriptor(&layout_.geometry, page, &address));
    // The test made the descriptor page accessible before inspection.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    return nalloc_page_descriptor_kind(
        *reinterpret_cast<const nalloc_page_descriptor *>(address));
    // NOLINTEND(performance-no-int-to-ptr)
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_SYSTEM_ERROR};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
};

TEST(RetentionPolicy, UsesCompactCallerOwnedValuesAndRejectsInvalidLimits) {
  EXPECT_EQ(sizeof(nalloc_retention_policy), NALLOC_RETENTION_POLICY_BYTES);
  EXPECT_EQ(sizeof(nalloc_retention_result), NALLOC_RETENTION_RESULT_BYTES);
  EXPECT_EQ(NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 4096U);
  const nalloc_retention_policy valid{512U, 1024U, 32U, 4U, 0U};
  const nalloc_retention_policy zero_budget{0U, 0U, 1U, 1U, 0U};
  const nalloc_retention_policy inverted_run{0U, 1U, 2U, 1U, 0U};
  const nalloc_retention_policy excess_limit{4097U, 4096U, 1U, 8U, 0U};
  const nalloc_retention_policy excess_runs{0U, 4096U, 1U, 9U, 0U};
  EXPECT_TRUE(nalloc_retention_policy_is_canonical(&valid));
  EXPECT_FALSE(nalloc_retention_policy_is_canonical(nullptr));
  EXPECT_FALSE(nalloc_retention_policy_is_canonical(&zero_budget));
  EXPECT_FALSE(nalloc_retention_policy_is_canonical(&inverted_run));
  EXPECT_FALSE(nalloc_retention_policy_is_canonical(&excess_limit));
  EXPECT_FALSE(nalloc_retention_policy_is_canonical(&excess_runs));

  std::uint16_t retained_pages = 17U;
  EXPECT_FALSE(
      nalloc_retention_owner_retained_pages(nullptr, nullptr, &retained_pages));
  EXPECT_EQ(retained_pages, 17U);
}

TEST_F(RetentionPolicyPlatform, PrefersWholeRetainedChunkBeforeEarlierRun) {
  require_layout();
  const nalloc_chunk_id partial_chunk = acquire(0U);
  const nalloc_chunk_id whole_chunk = acquire(1U);
  const nalloc_page_id partial = chunk_first(partial_chunk);
  const nalloc_page_id whole = chunk_first(whole_chunk);
  ASSERT_TRUE(retain(partial, 32U));
  ASSERT_TRUE(retain(whole, NALLOC_CHUNK_PAGES));
  std::uint16_t retained_pages = 0U;
  ASSERT_TRUE(nalloc_retention_owner_retained_pages(&arena_, &layout_,
                                                    &retained_pages));
  EXPECT_EQ(retained_pages, NALLOC_CHUNK_PAGES + 32U);
  const std::uintptr_t whole_payload =
      nalloc_geometry_page_address(&layout_.geometry, whole);
  ASSERT_EQ(nalloc_vm_protect(backend_, whole_payload,
                              layout_.page_size * NALLOC_CHUNK_PAGES,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);

  RecordingBackend recording{backend_};
  const nalloc_vm_backend injected = make_recording_backend(recording);
  const nalloc_retention_policy policy{0U, NALLOC_CHUNK_PAGES, 1U, 1U, 0U};
  const nalloc_retention_result result =
      nalloc_retention_reclaim_owner(&policy, &arena_, &layout_, &injected);
  EXPECT_EQ(result.outcome, NALLOC_RETENTION_PARTIAL);
  EXPECT_EQ(result.retained_pages_observed, NALLOC_CHUNK_PAGES + 32U);
  EXPECT_EQ(result.attempted_pages, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(result.reclaimed_pages, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(result.attempted_runs, 1U);
  EXPECT_EQ(result.reclaimed_runs, 1U);
  EXPECT_EQ(recording.decommit_calls, 1U);
  EXPECT_EQ(recording.decommitted_address, whole_payload);
  EXPECT_TRUE(nalloc_descriptor_chunk_is_unused(&layout_, whole_chunk));
  EXPECT_EQ(kind(partial), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(RetentionPolicyPlatform, PreservesWholeChunkForSubchunkSoftExcess) {
  require_layout();
  const nalloc_chunk_id chunk = acquire(0U);
  const nalloc_page_id first = chunk_first(chunk);
  ASSERT_TRUE(retain(first, NALLOC_CHUNK_PAGES));

  RecordingBackend recording{backend_};
  const nalloc_vm_backend injected = make_recording_backend(recording);
  const nalloc_retention_policy policy{NALLOC_CHUNK_PAGES / 2U,
                                       NALLOC_CHUNK_PAGES, 1U, 1U, 0U};
  const nalloc_retention_result result =
      nalloc_retention_reclaim_owner(&policy, &arena_, &layout_, &injected);
  EXPECT_EQ(result.outcome, NALLOC_RETENTION_PARTIAL);
  EXPECT_EQ(result.retained_pages_observed, NALLOC_CHUNK_PAGES);
  EXPECT_EQ(result.attempted_pages, 0U);
  EXPECT_EQ(result.reclaimed_pages, 0U);
  EXPECT_EQ(recording.decommit_calls, 0U);
  EXPECT_EQ(kind(first), NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(RetentionPolicyPlatform, AppliesMinimumAndPageBudgetToPartialRuns) {
  require_layout();
  const nalloc_chunk_id chunk = acquire(0U);
  const nalloc_page_id first = chunk_first(chunk);
  ASSERT_TRUE(retain(first, 8U));
  const nalloc_page_id larger = nalloc_page_id_make(first.value + 16U);
  ASSERT_TRUE(retain(larger, 32U));

  RecordingBackend recording{backend_};
  const nalloc_vm_backend injected = make_recording_backend(recording);
  const nalloc_retention_policy policy{0U, 20U, 16U, 2U, 0U};
  const nalloc_retention_result result =
      nalloc_retention_reclaim_owner(&policy, &arena_, &layout_, &injected);
  EXPECT_EQ(result.outcome, NALLOC_RETENTION_PARTIAL);
  EXPECT_EQ(result.retained_pages_observed, 40U);
  EXPECT_EQ(result.attempted_pages, 20U);
  EXPECT_EQ(result.reclaimed_pages, 20U);
  EXPECT_EQ(result.reclaimed_runs, 1U);
  EXPECT_EQ(recording.decommitted_address,
            nalloc_geometry_page_address(&layout_.geometry, larger));
  EXPECT_EQ(recording.decommitted_bytes, layout_.page_size * 20U);
  EXPECT_EQ(kind(first), NALLOC_PAGE_KIND_RETAINED);
  EXPECT_EQ(kind(larger), NALLOC_PAGE_KIND_UNUSED);
  EXPECT_EQ(kind(nalloc_page_id_make(larger.value + 19U)),
            NALLOC_PAGE_KIND_UNUSED);
  EXPECT_EQ(kind(nalloc_page_id_make(larger.value + 20U)),
            NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(RetentionPolicyPlatform, StopsAfterExactVmFailureAndPreservesProgress) {
  require_layout();
  const nalloc_chunk_id chunk = acquire(0U);
  const nalloc_page_id first = chunk_first(chunk);
  ASSERT_TRUE(retain(first, 16U));
  const nalloc_page_id second = nalloc_page_id_make(first.value + 32U);
  ASSERT_TRUE(retain(second, 16U));

  RecordingBackend recording{backend_, 0U, 2U};
  const nalloc_vm_backend injected = make_recording_backend(recording);
  const nalloc_retention_policy policy{0U, 32U, 1U, 2U, 0U};
  const nalloc_retention_result result =
      nalloc_retention_reclaim_owner(&policy, &arena_, &layout_, &injected);
  EXPECT_EQ(result.outcome, NALLOC_RETENTION_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(result.retained_pages_observed, 32U);
  EXPECT_EQ(result.attempted_pages, 32U);
  EXPECT_EQ(result.reclaimed_pages, 16U);
  EXPECT_EQ(result.attempted_runs, 2U);
  EXPECT_EQ(result.reclaimed_runs, 1U);
  EXPECT_EQ(kind(first), NALLOC_PAGE_KIND_UNUSED);
  EXPECT_EQ(kind(second), NALLOC_PAGE_KIND_QUARANTINED);
}

TEST_F(RetentionPolicyPlatform, RejectsCrossPlaneMismatchBeforeVmWork) {
  require_layout();
  const nalloc_chunk_id chunk = acquire(0U);
  const nalloc_page_id first = chunk_first(chunk);
  ASSERT_TRUE(retain(first, 16U));
  ASSERT_TRUE(nalloc_page_arena_try_claim_range(&arena_, &layout_, first, 1U));

  RecordingBackend recording{backend_};
  const nalloc_vm_backend injected = make_recording_backend(recording);
  const nalloc_retention_policy policy{0U, 16U, 1U, 1U, 0U};
  const nalloc_retention_result result =
      nalloc_retention_reclaim_owner(&policy, &arena_, &layout_, &injected);
  EXPECT_EQ(result.outcome, NALLOC_RETENTION_INVALID);
  EXPECT_EQ(result.operation_status, NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(result.retained_pages_observed, 0U);
  EXPECT_EQ(result.attempted_pages, 0U);
  EXPECT_EQ(recording.decommit_calls, 0U);
  EXPECT_TRUE(
      nalloc_page_arena_try_release_range(&arena_, &layout_, first, 1U));
}

TEST_F(RetentionPolicyPlatform, ReclaimsEightChunkProductionCeiling) {
  require_layout();
  for (std::uint16_t entry = 0U; entry < NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
       ++entry) {
    const nalloc_chunk_id chunk = acquire(entry);
    const nalloc_page_id first = chunk_first(chunk);
    ASSERT_TRUE(retain(first, NALLOC_CHUNK_PAGES));
    ASSERT_EQ(
        nalloc_vm_protect(
            backend_, nalloc_geometry_page_address(&layout_.geometry, first),
            layout_.page_size * NALLOC_CHUNK_PAGES, NALLOC_VM_ACCESS_NONE),
        NALLOC_VM_OK);
  }

  RecordingBackend recording{backend_};
  const nalloc_vm_backend injected = make_recording_backend(recording);
  const nalloc_retention_policy policy{0U, NALLOC_RETENTION_OWNER_PAGE_CAPACITY,
                                       1U, NALLOC_PAGE_ARENA_CHUNK_CAPACITY,
                                       0U};
  const nalloc_retention_result result =
      nalloc_retention_reclaim_owner(&policy, &arena_, &layout_, &injected);
  EXPECT_EQ(result.outcome, NALLOC_RETENTION_OK);
  EXPECT_EQ(result.retained_pages_observed,
            NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(result.attempted_pages, NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(result.reclaimed_pages, NALLOC_RETENTION_OWNER_PAGE_CAPACITY);
  EXPECT_EQ(result.attempted_runs, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
  EXPECT_EQ(result.reclaimed_runs, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
  EXPECT_EQ(recording.decommit_calls, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));
}

} // namespace
