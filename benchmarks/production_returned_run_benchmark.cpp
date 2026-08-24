#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/returned_run.h"
#include "test-support/chunk_claim_groups.h"
#include "test-support/run_head_records.h"

namespace {

constexpr std::uint32_t return_group_count = 4U;

bool reset_return_claim_plane() {
  for (std::uint32_t group = 0U; group < return_group_count; ++group) {
    if (!nalloc_test_chunk_claim_group_reset(
            group, nalloc_chunk_id_make(group * NALLOC_CHUNK_CLAIM_CAPACITY),
            NALLOC_CHUNK_CLAIM_CAPACITY)) {
      return false;
    }
  }
  return nalloc_test_chunk_claim_directory_reset(0U, return_group_count);
}

bool resolve_returned_run(void *, nalloc_page_id page,
                          nalloc_run_head_record **record) {
  if (record == nullptr) {
    return false;
  }
  *record = nalloc_test_run_head_record(page.value);
  return *record != nullptr;
}

class ReturnedRunFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    run_count_ = static_cast<std::uint16_t>(state.range(0));
    if (backend_ == nullptr || run_count_ == 0U ||
        !reset_return_claim_plane() ||
        !nalloc_test_run_head_record_range_reset(
            0U, NALLOC_TEST_RUN_HEAD_RECORD_COUNT) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(&arena_,
                                      nalloc_owner_token_make(UINT32_C(29)))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    ready_ = nalloc_page_arena_acquire_chunk(
                 &arena_, nalloc_test_chunk_claim_directory(),
                 nalloc_test_chunk_claim_groups(), return_group_count, &layout_,
                 backend_, 0U, 0U, return_group_count, &chunk)
                     .outcome == NALLOC_PAGE_ARENA_OK &&
             prepare_chain();
  }

  void TearDown(const benchmark::State &) override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  bool prepare_chain() {
    head_ = nalloc_page_id_invalid();
    for (std::uint16_t index = 0U; index < run_count_; ++index) {
      nalloc_page_id page = nalloc_page_id_invalid();
      nalloc_page_descriptor descriptor{};
      nalloc_run_head_stamp stamp{};
      const std::size_t span = layout_.page_size * NALLOC_RUN_HEAD_MIN_PAGES;
      if (span > UINT32_MAX ||
          !nalloc_page_arena_allocate_run(&arena_, &layout_, 0U,
                                          NALLOC_RUN_HEAD_MIN_PAGES, &page) ||
          !nalloc_page_descriptor_make_page_run(
              {page, NALLOC_RUN_HEAD_MIN_PAGES, 0U}, &descriptor) ||
          nalloc_page_arena_publish_reserved_run(
              &arena_, &layout_, backend_, page, NALLOC_RUN_HEAD_MIN_PAGES,
              descriptor)
                  .outcome != NALLOC_PAGE_ARENA_OK ||
          nalloc_run_head_activate(
              nalloc_test_run_head_record(page.value), arena_.owner,
              {static_cast<std::uint32_t>(span), NALLOC_RUN_HEAD_MIN_PAGES, 0U,
               0U, static_cast<std::uint8_t>(layout_.geometry.page_shift),
               NALLOC_RUN_HEAD_FLAG_COMMITTED},
              &stamp) != NALLOC_RUN_HEAD_OK ||
          nalloc_run_head_begin_return(nalloc_test_run_head_record(page.value),
                                       stamp) != NALLOC_RUN_HEAD_OK ||
          nalloc_run_head_publish_returned(
              nalloc_test_run_head_record(page.value), stamp, head_) !=
              NALLOC_RUN_HEAD_OK) {
        return false;
      }
      head_ = page;
    }
    return true;
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_page_id head_{nalloc_page_id_invalid()};
  std::uint16_t run_count_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(ReturnedRunFixture, reclaim_chain)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("returned-run setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_returned_run_result result = nalloc_returned_run_reclaim_chain(
        &arena_, &layout_, {resolve_returned_run, nullptr}, head_);
    benchmark::DoNotOptimize(result);
    if (result.outcome != NALLOC_RETURNED_RUN_OK ||
        result.reclaimed_count != run_count_) {
      state.SkipWithError("returned-run reconciliation failed");
      break;
    }
    state.PauseTiming();
    ready_ = prepare_chain();
    state.ResumeTiming();
    if (!ready_) {
      state.SkipWithError("returned-run reset failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * run_count_);
}

BENCHMARK_REGISTER_F(ReturnedRunFixture, reclaim_chain)
    ->ArgName("runs")
    ->Arg(1)
    ->Arg(64);

} // namespace
