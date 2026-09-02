#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <benchmark/benchmark.h>

#include "nalloc/internal/extent_descriptor.h"
#include "nalloc/internal/extent_plane.h"
#include "nalloc/internal/metadata_commit.h"

namespace {

constexpr std::size_t page_size = 4096U;
constexpr std::uint32_t anchor_page = NALLOC_CHUNK_PAGES;

struct ExtentPlaneStorage {
  alignas(page_size) std::array<std::byte, page_size> root{};
  alignas(page_size) std::array<std::byte, page_size> commit_state{};
  alignas(page_size) std::array<std::byte, page_size> head_state{};
  alignas(page_size) std::array<std::byte, page_size> heads{};
};

nalloc_vm_status plane_query(void *, nalloc_vm_info *info) {
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status plane_reserve(void *, std::size_t, std::size_t,
                               nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status plane_commit(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_OK;
}

nalloc_vm_status plane_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status plane_protect(void *, std::uintptr_t, std::size_t,
                               nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status plane_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend plane_backend() {
  return {nullptr,       plane_query,   plane_reserve,
          plane_commit,  plane_range,   plane_range,
          plane_protect, plane_release, nalloc_vm_unsupported_huge_page};
}

nalloc_geometry_layout plane_layout(ExtentPlaneStorage &storage) {
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.geometry.page_shift = NALLOC_EXTENT_PAGE_SHIFT;
  layout.geometry.page_count = 2U * NALLOC_CHUNK_PAGES;
  layout.geometry.chunk_count = 2U;
  layout.ordinary_chunk_count = 1U;
  layout.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE] = std::uintptr_t{0x10000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] = std::uintptr_t{0x20000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = std::uintptr_t{0x30000000U};
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_PAGE_RANGE] =
      reinterpret_cast<std::uintptr_t>(storage.heads.data()) -
      std::uintptr_t{anchor_page} * NALLOC_GEOMETRY_PAGE_RANGE_RECORD_BYTES;
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_PAGE_RANGE] =
      layout.geometry.page_count * NALLOC_GEOMETRY_PAGE_RANGE_RECORD_BYTES;
  layout.bases[NALLOC_GEOMETRY_REGION_PAGE_RANGE_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.head_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_PAGE_RANGE_COMMIT_STATE] =
      page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.commit_state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
      reinterpret_cast<std::uintptr_t>(storage.root.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = page_size;
  return layout;
}

void extent_plane_ready_resolve(benchmark::State &state) {
  ExtentPlaneStorage storage;
  bool initialized = nalloc_metadata_commit_array_initialize(
      reinterpret_cast<nalloc_metadata_commit_record *>(storage.root.data()),
      storage.root.size() / NALLOC_METADATA_COMMIT_RECORD_BYTES);
  nalloc_geometry_layout layout = plane_layout(storage);
  const nalloc_vm_backend backend = plane_backend();
  nalloc_extent_head_record *record = nullptr;
  initialized =
      initialized && nalloc_extent_plane_prepare(
                         &layout, nalloc_page_id_make(anchor_page),
                         nalloc_owner_token_make(1U), &backend, &record)
                             .outcome == NALLOC_METADATA_TRANSACTION_READY;
  if (!initialized) {
    state.SkipWithError("extent-plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_extent_head_record *resolved = nullptr;
    bool found = nalloc_extent_plane_resolve(
        &layout, nalloc_page_id_make(anchor_page), &resolved);
    benchmark::DoNotOptimize(found);
    benchmark::DoNotOptimize(resolved);
  }
}

struct DescriptorStorage {
  std::vector<std::byte> bytes;
  nalloc_geometry_layout layout{};
};

bool descriptor_storage_initialize(std::uint32_t requested_pages,
                                   DescriptorStorage &storage) {
  const std::uint32_t total_pages = NALLOC_CHUNK_PAGES + requested_pages;
  const std::uint32_t chunks =
      (total_pages >> NALLOC_CHUNK_PAGE_SHIFT) +
      ((total_pages & (NALLOC_CHUNK_PAGES - 1U)) != 0U ? 1U : 0U);
  const std::size_t usable = static_cast<std::size_t>(chunks) * page_size;
  storage.bytes.assign(usable + page_size, std::byte{});
  std::uintptr_t base = 0U;
  if (!nalloc_uintptr_try_align_up(
          reinterpret_cast<std::uintptr_t>(storage.bytes.data()), page_size,
          &base)) {
    return false;
  }
  storage.layout.page_size = page_size;
  storage.layout.geometry.page_shift = NALLOC_EXTENT_PAGE_SHIFT;
  storage.layout.geometry.page_count = total_pages;
  storage.layout.geometry.chunk_count = chunks;
  storage.layout.geometry.descriptor_base = base;
  storage.layout.geometry.descriptor_bytes =
      static_cast<std::uintptr_t>(total_pages) * NALLOC_DESCRIPTOR_BYTES;
  storage.layout.ordinary_chunk_count = 1U;
  storage.layout.bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = base;
  storage.layout.usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] = usable;
  return true;
}

void extent_descriptor_publish_retire(benchmark::State &state) {
  const auto requested_pages = static_cast<std::uint32_t>(state.range(0));
  DescriptorStorage storage;
  nalloc_page_descriptor live{};
  const nalloc_page_id anchor = nalloc_page_id_make(anchor_page);
  if (!descriptor_storage_initialize(requested_pages, storage) ||
      !nalloc_page_descriptor_make_extent(
          {anchor, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED}, &live)) {
    state.SkipWithError("extent-descriptor setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    bool succeeded = nalloc_extent_descriptor_try_publish(
                         &storage.layout, anchor, requested_pages, live) &&
                     nalloc_extent_descriptor_try_retire(
                         &storage.layout, anchor, requested_pages, live);
    benchmark::DoNotOptimize(succeeded);
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(requested_pages));
}

BENCHMARK(extent_plane_ready_resolve);
BENCHMARK(extent_descriptor_publish_retire)
    ->Arg(64)
    ->Arg(NALLOC_CHUNK_PAGES)
    ->Arg(NALLOC_CHUNK_PAGES + 1U)
    ->Arg(8192)
    ->Arg(NALLOC_EXTENT_DESCRIPTOR_PAGE_COUNT_MAX);

} // namespace
