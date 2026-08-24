#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t benchmark_group_count = 4U;

bool reset_claim_plane() {
  for (std::uint32_t group = 0U; group < benchmark_group_count; ++group) {
    if (!nalloc_test_chunk_claim_group_reset(
            group, nalloc_chunk_id_make(group * NALLOC_CHUNK_CLAIM_CAPACITY),
            NALLOC_CHUNK_CLAIM_CAPACITY)) {
      return false;
    }
  }
  return nalloc_test_chunk_claim_directory_reset(0U, benchmark_group_count);
}

void claim_directory_select_release(benchmark::State &state) {
  if (!reset_claim_plane()) {
    state.SkipWithError("claim-plane initialization failed");
    return;
  }
  nalloc_chunk_claim_directory *const directory =
      nalloc_test_chunk_claim_directory();
  std::uint32_t cursor = 0U;
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    std::uint32_t group = 0U;
    const nalloc_chunk_claim_directory_result claimed =
        nalloc_chunk_claim_directory_try_claim(
            directory, nalloc_test_chunk_claim_groups(), benchmark_group_count,
            cursor, static_cast<std::uint16_t>(cursor), 1U, &chunk, &group);
    const bool released = claimed == NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED &&
                          nalloc_chunk_claim_directory_release_checked(
                              directory, nalloc_test_chunk_claim_groups(),
                              benchmark_group_count, chunk);
    benchmark::DoNotOptimize(chunk.value);
    if (!released) {
      state.SkipWithError("claim/release failed");
      break;
    }
    cursor = (group + 1U) % benchmark_group_count;
  }
}

void claim_directory_ceiling_empty(benchmark::State &state) {
  if (!nalloc_test_chunk_claim_directory_reset(
          0U, NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY) ||
      !nalloc_test_chunk_claim_directory_clear_all_hints()) {
    state.SkipWithError("ceiling directory initialization failed");
    return;
  }
  nalloc_chunk_claim_directory *const directory =
      nalloc_test_chunk_claim_directory();
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    std::uint32_t group = 0U;
    nalloc_chunk_claim_directory_result result =
        nalloc_chunk_claim_directory_try_claim(
            directory, nalloc_test_chunk_claim_groups(),
            NALLOC_CHUNK_CLAIM_DIRECTORY_CAPACITY, 0U, 0U, 1U, &chunk, &group);
    benchmark::DoNotOptimize(result);
    if (result != NALLOC_CHUNK_CLAIM_DIRECTORY_UNAVAILABLE) {
      state.SkipWithError("empty ceiling directory returned a claim");
      break;
    }
  }
}

class PageArenaFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane() ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(&arena_,
                                      nalloc_owner_token_make(UINT32_C(41)))) {
      ready_ = false;
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    ready_ = nalloc_page_arena_acquire_chunk(
                 &arena_, nalloc_test_chunk_claim_directory(),
                 nalloc_test_chunk_claim_groups(), benchmark_group_count,
                 &layout_, backend_, 0U, 0U, benchmark_group_count, &chunk)
                 .outcome == NALLOC_PAGE_ARENA_OK;
  }

  void TearDown(const benchmark::State &) override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(PageArenaFixture, local_page_allocate_release)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_page_id page = nalloc_page_id_invalid();
    const bool allocated =
        nalloc_page_arena_allocate_run(&arena_, &layout_, 0U, 1U, &page);
    const bool released = allocated && nalloc_page_arena_release_run_checked(
                                           &arena_, &layout_, page, 1U);
    benchmark::DoNotOptimize(page.value);
    if (!released) {
      state.SkipWithError("local page operation failed");
      break;
    }
  }
}

BENCHMARK_DEFINE_F(PageArenaFixture, local_run_32_allocate_release)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_page_id page = nalloc_page_id_invalid();
    const bool allocated =
        nalloc_page_arena_allocate_run(&arena_, &layout_, 0U, 32U, &page);
    const bool released = allocated && nalloc_page_arena_release_run_checked(
                                           &arena_, &layout_, page, 32U);
    benchmark::DoNotOptimize(page.value);
    if (!released) {
      state.SkipWithError("local run operation failed");
      break;
    }
  }
}

BENCHMARK(claim_directory_select_release);
BENCHMARK(claim_directory_ceiling_empty);
BENCHMARK_REGISTER_F(PageArenaFixture, local_page_allocate_release);
BENCHMARK_REGISTER_F(PageArenaFixture, local_run_32_allocate_release);

} // namespace
