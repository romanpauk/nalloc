#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/extent_descriptor.h"
#include "nalloc/internal/metadata_commit.h"

namespace {

constexpr std::size_t page_size = 4096U;

struct ExtentDescriptorVm {
  std::atomic<unsigned int> commit_calls{0U};
  std::atomic<unsigned int> decommit_calls{0U};
  unsigned int failed_commit_call{};
};

nalloc_vm_status descriptor_query(void *, nalloc_vm_info *info) {
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status descriptor_unsupported_reserve(void *, std::size_t,
                                                std::size_t,
                                                nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status descriptor_commit(void *context, std::uintptr_t address,
                                   std::size_t bytes) {
  auto &vm = *static_cast<ExtentDescriptorVm *>(context);
  if (address == 0U || address % page_size != 0U || bytes != page_size) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const unsigned int call =
      vm.commit_calls.fetch_add(1U, std::memory_order_relaxed) + 1U;
  return call == vm.failed_commit_call ? NALLOC_VM_OUT_OF_MEMORY : NALLOC_VM_OK;
}

nalloc_vm_status descriptor_decommit(void *context, std::uintptr_t address,
                                     std::size_t bytes) {
  auto &vm = *static_cast<ExtentDescriptorVm *>(context);
  vm.decommit_calls.fetch_add(1U, std::memory_order_relaxed);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  std::memset(reinterpret_cast<void *>(address), 0, bytes);
  return NALLOC_VM_OK;
}

nalloc_vm_status descriptor_unsupported_range(void *, std::uintptr_t,
                                              std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status descriptor_unsupported_protect(void *, std::uintptr_t,
                                                std::size_t, nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status descriptor_unsupported_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend descriptor_backend(ExtentDescriptorVm &vm) {
  return {&vm,
          descriptor_query,
          descriptor_unsupported_reserve,
          descriptor_commit,
          descriptor_decommit,
          descriptor_unsupported_range,
          descriptor_unsupported_protect,
          descriptor_unsupported_release,
          nalloc_vm_unsupported_huge_page};
}

class ExtentDescriptor : public ::testing::Test {
protected:
  void configure(std::uint32_t extent_pages) {
    const std::uint32_t total_pages = NALLOC_CHUNK_PAGES + extent_pages;
    const std::uint32_t chunks =
        (total_pages + NALLOC_CHUNK_PAGES - 1U) / NALLOC_CHUNK_PAGES;
    const std::size_t descriptor_bytes =
        static_cast<std::size_t>(chunks) * page_size;
    descriptor_storage_.assign(descriptor_bytes + page_size, std::byte{});
    commit_storage_.assign(4U * page_size, std::byte{});
    std::uintptr_t descriptor_base = 0U;
    std::uintptr_t commit_base = 0U;
    ASSERT_TRUE(nalloc_uintptr_try_align_up(
        reinterpret_cast<std::uintptr_t>(descriptor_storage_.data()), page_size,
        &descriptor_base));
    ASSERT_TRUE(nalloc_uintptr_try_align_up(
        reinterpret_cast<std::uintptr_t>(commit_storage_.data()), page_size,
        &commit_base));

    layout_ = {};
    layout_.page_size = page_size;
    layout_.geometry.page_shift = NALLOC_EXTENT_PAGE_SHIFT;
    layout_.geometry.page_count = total_pages;
    layout_.geometry.chunk_count = chunks;
    layout_.geometry.descriptor_base = descriptor_base;
    layout_.geometry.descriptor_bytes =
        static_cast<std::uintptr_t>(total_pages) * NALLOC_DESCRIPTOR_BYTES;
    layout_.ordinary_chunk_count = 1U;
    layout_.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE] =
        std::uintptr_t{0x10000000U};
    layout_.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] = page_size;
    layout_.bases[NALLOC_GEOMETRY_REGION_CHUNK] = std::uintptr_t{0x20000000U};
    layout_.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = page_size;
    layout_.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = descriptor_base;
    layout_.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = descriptor_bytes;
    layout_.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] = commit_base;
    layout_.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] = 2U * page_size;
    layout_.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
        commit_base + 2U * page_size;
    layout_.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = page_size;
    ASSERT_TRUE(nalloc_metadata_commit_array_initialize(
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        reinterpret_cast<nalloc_metadata_commit_record *>(
            layout_.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT]),
        page_size / NALLOC_METADATA_COMMIT_RECORD_BYTES));
  }

  nalloc_page_descriptor extent_descriptor(std::uint8_t flags = 0U) {
    nalloc_page_descriptor descriptor{};
    EXPECT_TRUE(nalloc_page_descriptor_make_extent(
        {nalloc_page_id_make(NALLOC_CHUNK_PAGES), flags}, &descriptor));
    return descriptor;
  }

  nalloc_page_descriptor &at(std::uint32_t page) {
    const std::uintptr_t address = nalloc_geometry_descriptor(
        &layout_.geometry, nalloc_page_id_make(page));
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return *reinterpret_cast<nalloc_page_descriptor *>(address);
  }

  std::vector<std::byte> descriptor_storage_;
  std::vector<std::byte> commit_storage_;
  nalloc_geometry_layout layout_{};
};

TEST_F(ExtentDescriptor, PreparesPublishesResolvesAndRetiresAcrossChunks) {
  constexpr std::uint32_t requested_pages = NALLOC_CHUNK_PAGES + 1U;
  configure(requested_pages);
  ExtentDescriptorVm vm;
  const nalloc_vm_backend backend = descriptor_backend(vm);
  const nalloc_page_id anchor = nalloc_page_id_make(NALLOC_CHUNK_PAGES);
  nalloc_page_descriptor resolved{};
  EXPECT_FALSE(
      nalloc_extent_descriptor_resolve_live(&layout_, anchor, &resolved));
  ASSERT_EQ(nalloc_extent_descriptor_prepare(&layout_, &backend,
                                             nalloc_owner_token_make(1U),
                                             anchor, requested_pages)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 3U);

  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_MIXED;
  ASSERT_TRUE(nalloc_extent_descriptor_try_free_state(&layout_, anchor,
                                                      requested_pages, &state));
  EXPECT_EQ(state, NALLOC_DESCRIPTOR_SPAN_FRESH);
  const nalloc_page_descriptor live =
      extent_descriptor(NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  ASSERT_TRUE(nalloc_extent_descriptor_try_publish(&layout_, anchor,
                                                   requested_pages, live));
  ASSERT_TRUE(nalloc_extent_descriptor_resolve_live(
      &layout_, nalloc_page_id_make(anchor.value + requested_pages - 1U),
      &resolved));
  EXPECT_EQ(nalloc_page_descriptor_raw(resolved),
            nalloc_page_descriptor_raw(live));
  ASSERT_TRUE(nalloc_extent_descriptor_try_retire(&layout_, anchor,
                                                  requested_pages, live));
  EXPECT_EQ(nalloc_page_descriptor_kind(at(anchor.value)),
            NALLOC_PAGE_KIND_RETAINED);
  EXPECT_EQ(
      nalloc_page_descriptor_kind(at(anchor.value + requested_pages - 1U)),
      NALLOC_PAGE_KIND_RETAINED);
}

TEST_F(ExtentDescriptor, PreparesAndTransitionsTheOneGiBCeiling) {
  configure(NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX);
  ExtentDescriptorVm vm;
  const nalloc_vm_backend backend = descriptor_backend(vm);
  const nalloc_page_id anchor = nalloc_page_id_make(NALLOC_CHUNK_PAGES);
  ASSERT_EQ(nalloc_extent_descriptor_prepare(
                &layout_, &backend, nalloc_owner_token_make(2U), anchor,
                NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX)
                .outcome,
            NALLOC_METADATA_TRANSACTION_READY);
  EXPECT_EQ(vm.commit_calls.load(std::memory_order_relaxed), 514U);
  const nalloc_page_descriptor live = extent_descriptor();
  ASSERT_TRUE(nalloc_extent_descriptor_try_publish(
      &layout_, anchor, NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX, live));
  EXPECT_EQ(nalloc_page_descriptor_raw(at(
                anchor.value + NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX - 1U)),
            nalloc_page_descriptor_raw(live));
  ASSERT_TRUE(nalloc_extent_descriptor_try_retire(
      &layout_, anchor, NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX, live));
  EXPECT_EQ(nalloc_page_descriptor_kind(at(anchor.value)),
            NALLOC_PAGE_KIND_UNUSED);
  for (std::uint32_t page = 0U; page < NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX;
       ++page) {
    at(anchor.value + page) = nalloc_page_descriptor_retained();
  }
  ASSERT_TRUE(nalloc_extent_descriptor_try_free_prefix(
      &layout_, anchor, NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX,
      NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX));
  ASSERT_TRUE(nalloc_extent_descriptor_finish_decommit(
      &layout_, anchor, NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX,
      NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX));
  EXPECT_EQ(nalloc_page_descriptor_kind(at(anchor.value)),
            NALLOC_PAGE_KIND_UNUSED);
  EXPECT_EQ(nalloc_page_descriptor_kind(at(
                anchor.value + NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX - 1U)),
            NALLOC_PAGE_KIND_UNUSED);
}

TEST_F(ExtentDescriptor, FailedLaterPreparationNeverMutatesDescriptors) {
  constexpr std::uint32_t requested_pages = NALLOC_CHUNK_PAGES + 1U;
  configure(requested_pages);
  ExtentDescriptorVm vm;
  vm.failed_commit_call = 3U;
  const nalloc_vm_backend backend = descriptor_backend(vm);
  const nalloc_page_id anchor = nalloc_page_id_make(NALLOC_CHUNK_PAGES);
  const nalloc_metadata_transaction_result transaction =
      nalloc_extent_descriptor_prepare(&layout_, &backend,
                                       nalloc_owner_token_make(3U), anchor,
                                       requested_pages);
  EXPECT_EQ(transaction.outcome, NALLOC_METADATA_TRANSACTION_QUARANTINED);
  EXPECT_EQ(transaction.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(nalloc_page_descriptor_kind(at(anchor.value)),
            NALLOC_PAGE_KIND_UNUSED);
  EXPECT_EQ(
      nalloc_page_descriptor_kind(at(anchor.value + requested_pages - 1U)),
      NALLOC_PAGE_KIND_UNUSED);
  nalloc_page_descriptor resolved{};
  EXPECT_FALSE(nalloc_extent_descriptor_resolve_live(
      &layout_, nalloc_page_id_make(anchor.value + requested_pages - 1U),
      &resolved));
}

TEST_F(ExtentDescriptor, DetectsMixedCorruptionBeforeAnyMutation) {
  constexpr std::uint32_t requested_pages = NALLOC_CHUNK_PAGES + 7U;
  configure(requested_pages);
  const nalloc_page_id anchor = nalloc_page_id_make(NALLOC_CHUNK_PAGES);
  const nalloc_page_descriptor live =
      extent_descriptor(NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  ASSERT_TRUE(nalloc_extent_descriptor_try_publish(&layout_, anchor,
                                                   requested_pages, live));
  at(anchor.value + NALLOC_CHUNK_PAGES) = nalloc_page_descriptor_unused();
  EXPECT_FALSE(nalloc_extent_descriptor_try_retire(&layout_, anchor,
                                                   requested_pages, live));
  EXPECT_EQ(nalloc_page_descriptor_raw(at(anchor.value)),
            nalloc_page_descriptor_raw(live));
  EXPECT_FALSE(nalloc_extent_descriptor_try_quarantine(&layout_, anchor,
                                                       requested_pages));
}

TEST_F(ExtentDescriptor, TracksMixedFreeStateAndQuarantinesExactRange) {
  constexpr std::uint32_t requested_pages = 64U;
  configure(requested_pages);
  const nalloc_page_id anchor = nalloc_page_id_make(NALLOC_CHUNK_PAGES);
  at(anchor.value + 3U) = nalloc_page_descriptor_retained();
  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_FRESH;
  ASSERT_TRUE(nalloc_extent_descriptor_try_free_state(&layout_, anchor,
                                                      requested_pages, &state));
  EXPECT_EQ(state, NALLOC_DESCRIPTOR_SPAN_MIXED);
  ASSERT_TRUE(nalloc_extent_descriptor_try_quarantine(&layout_, anchor,
                                                      requested_pages));
  EXPECT_EQ(nalloc_page_descriptor_kind(at(anchor.value)),
            NALLOC_PAGE_KIND_QUARANTINED);
  EXPECT_EQ(
      nalloc_page_descriptor_kind(at(anchor.value + requested_pages - 1U)),
      NALLOC_PAGE_KIND_QUARANTINED);
}

TEST_F(ExtentDescriptor, ValidatesAnExactRetainedPhysicalPrefix) {
  constexpr std::uint32_t requested_pages = NALLOC_CHUNK_PAGES + 7U;
  constexpr std::uint32_t retained_pages = NALLOC_CHUNK_PAGES - 3U;
  configure(requested_pages);
  const nalloc_page_id anchor = nalloc_page_id_make(NALLOC_CHUNK_PAGES);
  for (std::uint32_t page = 0U; page < retained_pages; ++page) {
    at(anchor.value + page) = nalloc_page_descriptor_retained();
  }
  EXPECT_TRUE(nalloc_extent_descriptor_try_free_prefix(
      &layout_, anchor, requested_pages, retained_pages));
  EXPECT_TRUE(nalloc_extent_descriptor_try_free_prefix(
      &layout_, anchor, retained_pages, requested_pages));

  at(anchor.value + 2U) = nalloc_page_descriptor_unused();
  at(anchor.value + retained_pages) = nalloc_page_descriptor_retained();
  EXPECT_FALSE(nalloc_extent_descriptor_try_free_prefix(
      &layout_, anchor, requested_pages, retained_pages));
  EXPECT_FALSE(nalloc_extent_descriptor_try_free_prefix(
      &layout_, anchor, requested_pages,
      NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX + 1U));
}

TEST_F(ExtentDescriptor, CompletesOrAbortsOneValidatedDecommitPrefix) {
  constexpr std::uint32_t extent_pages = NALLOC_CHUNK_PAGES + 7U;
  constexpr std::uint32_t retained_pages = NALLOC_CHUNK_PAGES - 3U;
  configure(extent_pages);
  const nalloc_page_id anchor = nalloc_page_id_make(NALLOC_CHUNK_PAGES);
  for (std::uint32_t page = 0U; page < retained_pages; ++page) {
    at(anchor.value + page) = nalloc_page_descriptor_retained();
  }
  ASSERT_TRUE(nalloc_extent_descriptor_try_free_prefix(
      &layout_, anchor, extent_pages, retained_pages));
  ASSERT_TRUE(nalloc_extent_descriptor_finish_decommit(
      &layout_, anchor, extent_pages, retained_pages));
  for (std::uint32_t page = 0U; page < extent_pages; ++page) {
    EXPECT_EQ(nalloc_page_descriptor_kind(at(anchor.value + page)),
              NALLOC_PAGE_KIND_UNUSED);
  }

  for (std::uint32_t page = 0U; page < retained_pages; ++page) {
    at(anchor.value + page) = nalloc_page_descriptor_retained();
  }
  ASSERT_TRUE(nalloc_extent_descriptor_try_free_prefix(
      &layout_, anchor, extent_pages, retained_pages));
  ASSERT_TRUE(nalloc_extent_descriptor_abort_decommit(
      &layout_, anchor, extent_pages, retained_pages));
  for (std::uint32_t page = 0U; page < extent_pages; ++page) {
    EXPECT_EQ(nalloc_page_descriptor_kind(at(anchor.value + page)),
              NALLOC_PAGE_KIND_QUARANTINED);
  }
  EXPECT_FALSE(nalloc_extent_descriptor_finish_decommit(&layout_, anchor,
                                                        extent_pages, 0U));
}

TEST_F(ExtentDescriptor, RejectsInvalidRangesDescriptorsAndOutputs) {
  configure(NALLOC_CHUNK_PAGES);
  const nalloc_page_id anchor = nalloc_page_id_make(NALLOC_CHUNK_PAGES);
  const nalloc_page_descriptor valid = extent_descriptor();
  EXPECT_FALSE(nalloc_extent_descriptor_range_is_valid(
      &layout_, nalloc_page_id_make(anchor.value + 1U), 1U, valid));
  EXPECT_FALSE(nalloc_extent_descriptor_range_is_valid(
      &layout_, anchor, NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX + 1U, valid));
  nalloc_page_descriptor wrong{};
  ASSERT_TRUE(nalloc_page_descriptor_make_extent(
      {nalloc_page_id_make(anchor.value + NALLOC_CHUNK_PAGES), 0U}, &wrong));
  EXPECT_FALSE(
      nalloc_extent_descriptor_range_is_valid(&layout_, anchor, 1U, wrong));
  nalloc_page_descriptor unchanged = wrong;
  EXPECT_FALSE(nalloc_extent_descriptor_resolve_live(
      &layout_, nalloc_page_id_make(0U), &unchanged));
  EXPECT_EQ(nalloc_page_descriptor_raw(unchanged),
            nalloc_page_descriptor_raw(wrong));
  layout_.geometry.descriptor_bytes -= NALLOC_DESCRIPTOR_BYTES;
  EXPECT_FALSE(
      nalloc_extent_descriptor_range_is_valid(&layout_, anchor, 1U, valid));
}

} // namespace
