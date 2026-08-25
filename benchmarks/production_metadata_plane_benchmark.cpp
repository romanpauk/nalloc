#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/metadata_transaction.h"
#include "test-support/metadata_commit_records.h"

namespace {

constexpr std::size_t page_size = 4096U;
constexpr std::size_t transaction_batch =
    NALLOC_TEST_METADATA_COMMIT_RECORD_COUNT;

struct SyntheticVm {
  std::uint64_t commit_calls{};
  std::uint64_t decommit_calls{};
};

nalloc_vm_status synthetic_query(void *, nalloc_vm_info *info) {
  *info = {page_size, page_size, 0U, 0U};
  return NALLOC_VM_OK;
}

nalloc_vm_status synthetic_reserve(void *, std::size_t, std::size_t,
                                   nalloc_vm_region *) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status synthetic_commit(void *context, std::uintptr_t, std::size_t) {
  ++static_cast<SyntheticVm *>(context)->commit_calls;
  return NALLOC_VM_OK;
}

nalloc_vm_status synthetic_decommit(void *context, std::uintptr_t,
                                    std::size_t) {
  ++static_cast<SyntheticVm *>(context)->decommit_calls;
  return NALLOC_VM_OK;
}

nalloc_vm_status synthetic_range(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status synthetic_protect(void *, std::uintptr_t, std::size_t,
                                   nalloc_vm_access) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_status synthetic_release(void *, nalloc_vm_region) {
  return NALLOC_VM_UNSUPPORTED;
}

nalloc_vm_backend synthetic_backend(SyntheticVm &vm) {
  return {&vm,
          synthetic_query,
          synthetic_reserve,
          synthetic_commit,
          synthetic_decommit,
          synthetic_range,
          synthetic_protect,
          synthetic_release,
          nalloc_vm_unsupported_huge_page};
}

nalloc_vm_status no_op_initializer(void *, std::uintptr_t, std::size_t) {
  return NALLOC_VM_OK;
}

nalloc_geometry_layout representative_layout() {
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.geometry.chunk_count = UINT32_C(8388608);
  layout.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE] = UINT64_C(0x100000000);
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] = std::size_t{64U}
                                                          << 20U;
  layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] = UINT64_C(0x200000000);
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = std::size_t{1U} << 30U;
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] = UINT64_C(0x300000000);
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] = std::size_t{2176U}
                                                             << 10U;
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = UINT64_C(0x400000000);
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = 2U * page_size;
  return layout;
}

void geometry_lifecycle_record(benchmark::State &state) {
  const nalloc_geometry_layout layout = representative_layout();
  std::uint32_t chunk = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    std::uintptr_t record = 0U;
    bool mapped = nalloc_geometry_layout_lifecycle_record_checked(
        &layout, nalloc_chunk_id_make(chunk), &record);
    benchmark::DoNotOptimize(mapped);
    benchmark::DoNotOptimize(record);
    chunk = (chunk + UINT32_C(65537)) % layout.geometry.chunk_count;
  }
}

void geometry_commit_location(benchmark::State &state) {
  const nalloc_geometry_layout layout = representative_layout();
  std::size_t page = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    const std::uintptr_t target =
        layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] + page * page_size;
    nalloc_geometry_commit_location location{};
    bool mapped = nalloc_geometry_layout_commit_location_checked(
        &layout, NALLOC_GEOMETRY_REGION_CHUNK, target, &location);
    benchmark::DoNotOptimize(mapped);
    benchmark::DoNotOptimize(location);
    page = (page + 257U) %
           (layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] / page_size);
  }
}

alignas(page_size)
    std::array<std::byte, transaction_batch * page_size> transaction_pages{};

void metadata_transaction_cold_synthetic(benchmark::State &state) {
  SyntheticVm vm;
  const nalloc_vm_backend backend = synthetic_backend(vm);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    state.PauseTiming();
    for (std::uint32_t index = 0U; index < transaction_batch; ++index) {
      if (!nalloc_test_metadata_commit_record_reset(index)) {
        state.SkipWithError("metadata commit initialization failed");
        return;
      }
    }
    state.ResumeTiming();
    for (std::uint32_t index = 0U; index < transaction_batch; ++index) {
      nalloc_metadata_transaction_result result =
          nalloc_metadata_transaction_execute(
              nalloc_test_metadata_commit_record(index),
              nalloc_owner_token_make(index + 1U), &backend,
              reinterpret_cast<std::uintptr_t>(transaction_pages.data()) +
                  static_cast<std::uintptr_t>(index) * page_size,
              page_size, no_op_initializer, nullptr);
      benchmark::DoNotOptimize(result);
    }
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(transaction_batch));
}

void metadata_transaction_observe(benchmark::State &state, bool ready) {
  SyntheticVm vm;
  const nalloc_vm_backend backend = synthetic_backend(vm);
  nalloc_metadata_commit_record *const record =
      nalloc_test_metadata_commit_record(0U);
  if (!nalloc_test_metadata_commit_record_reset(0U) || record == nullptr) {
    state.SkipWithError("metadata commit initialization failed");
    return;
  }
  nalloc_metadata_commit_stamp stamp{};
  if (nalloc_metadata_commit_try_begin(record, nalloc_owner_token_make(1U),
                                       &stamp) !=
      NALLOC_METADATA_COMMIT_ACQUIRED) {
    state.SkipWithError("metadata commit setup failed");
    return;
  }
  if (ready && nalloc_metadata_commit_publish(record, stamp) !=
                   NALLOC_METADATA_COMMIT_OK) {
    state.SkipWithError("metadata publication setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_metadata_transaction_result result =
        nalloc_metadata_transaction_execute(
            record, nalloc_owner_token_make(2U), &backend,
            reinterpret_cast<std::uintptr_t>(transaction_pages.data()),
            page_size, no_op_initializer, nullptr);
    benchmark::DoNotOptimize(result);
  }
}

void metadata_transaction_ready(benchmark::State &state) {
  metadata_transaction_observe(state, true);
}

void metadata_transaction_skip(benchmark::State &state) {
  metadata_transaction_observe(state, false);
}

struct PlaneStorage {
  alignas(page_size) std::array<std::byte, page_size> root{};
  alignas(page_size) std::array<std::byte, page_size> state{};
  alignas(page_size) std::array<std::byte, page_size> lifecycle{};
  alignas(page_size) std::array<std::byte, page_size> chunk{};
};

void metadata_plane_warm_ensure(benchmark::State &state) {
  PlaneStorage storage;
  nalloc_geometry_layout layout{};
  layout.page_size = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_LIFECYCLE] =
      reinterpret_cast<std::uintptr_t>(storage.lifecycle.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_LIFECYCLE] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_CHUNK] =
      reinterpret_cast<std::uintptr_t>(storage.chunk.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_CHUNK] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_STATE] =
      reinterpret_cast<std::uintptr_t>(storage.state.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_STATE] = page_size;
  layout.bases[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] =
      reinterpret_cast<std::uintptr_t>(storage.root.data());
  layout.usable_bytes[NALLOC_GEOMETRY_REGION_COMMIT_ROOT] = page_size;
  if (!nalloc_metadata_commit_array_initialize(
          reinterpret_cast<nalloc_metadata_commit_record *>(
              storage.root.data()),
          page_size / NALLOC_METADATA_COMMIT_RECORD_BYTES)) {
    state.SkipWithError("metadata root initialization failed");
    return;
  }
  SyntheticVm vm;
  const nalloc_vm_backend backend = synthetic_backend(vm);
  const nalloc_metadata_transaction_result setup = nalloc_metadata_page_ensure(
      &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
      reinterpret_cast<std::uintptr_t>(storage.lifecycle.data()),
      nalloc_owner_token_make(1U), &backend, no_op_initializer, nullptr);
  if (setup.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    state.SkipWithError("metadata plane setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_metadata_transaction_result result = nalloc_metadata_page_ensure(
        &layout, NALLOC_GEOMETRY_REGION_LIFECYCLE,
        reinterpret_cast<std::uintptr_t>(storage.lifecycle.data()),
        nalloc_owner_token_make(2U), &backend, no_op_initializer, nullptr);
    benchmark::DoNotOptimize(result);
  }
}

BENCHMARK(geometry_lifecycle_record);
BENCHMARK(geometry_commit_location);
BENCHMARK(metadata_transaction_cold_synthetic);
BENCHMARK(metadata_transaction_ready);
BENCHMARK(metadata_transaction_skip);
BENCHMARK(metadata_plane_warm_ensure);

} // namespace
