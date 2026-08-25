#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/retention_policy.h"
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
    if (ready_) {
      nalloc_page_id page = nalloc_page_id_invalid();
      nalloc_page_descriptor descriptor{};
      ready_ =
          nalloc_page_arena_allocate_run(&arena_, &layout_, 0U, 1U, &page) &&
          nalloc_page_descriptor_make_page_run({page, 1U, 0U}, &descriptor) &&
          nalloc_page_arena_publish_reserved_run(&arena_, &layout_, backend_,
                                                 page, 1U, descriptor)
                  .outcome == NALLOC_PAGE_ARENA_OK &&
          nalloc_page_arena_release_described_run_checked(&arena_, &layout_,
                                                          page, 1U);
    }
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

BENCHMARK_DEFINE_F(PageArenaFixture, descriptor_span_publish_retire)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  const auto page_count = static_cast<std::uint16_t>(state.range(0));
  const nalloc_page_id first = nalloc_page_id_make(0U);
  nalloc_page_descriptor descriptor{};
  if (!nalloc_page_descriptor_make_page_run({first, page_count, 0U},
                                            &descriptor)) {
    state.SkipWithError("descriptor construction failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    const bool published = nalloc_descriptor_span_publish_checked(
        &layout_, first, page_count, descriptor);
    const bool retired =
        published && nalloc_descriptor_span_retire_checked(
                         &layout_, first, page_count, descriptor);
    benchmark::DoNotOptimize(descriptor.bits);
    if (!retired) {
      state.SkipWithError("descriptor span operation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * page_count);
}

BENCHMARK_DEFINE_F(PageArenaFixture, retained_span_state_capture)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  const auto page_count = static_cast<std::uint16_t>(state.range(0));
  const nalloc_page_id first = nalloc_page_id_make(0U);
  nalloc_page_descriptor descriptor{};
  if (!nalloc_page_descriptor_make_page_run(
          {first, page_count, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED},
          &descriptor) ||
      !nalloc_descriptor_span_publish_checked(&layout_, first, page_count,
                                              descriptor) ||
      !nalloc_descriptor_span_retire_checked(&layout_, first, page_count,
                                             descriptor)) {
    state.SkipWithError("retained descriptor setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_descriptor_span_free_state free_state = NALLOC_DESCRIPTOR_SPAN_FRESH;
    const bool captured = nalloc_descriptor_span_free_state_checked(
        &layout_, first, page_count, &free_state);
    benchmark::DoNotOptimize(free_state);
    if (!captured || free_state != NALLOC_DESCRIPTOR_SPAN_RETAINED) {
      state.SkipWithError("retained descriptor capture failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * page_count);
}

BENCHMARK_DEFINE_F(PageArenaFixture, fully_committed_chunk_validation)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  const nalloc_page_id first = nalloc_page_id_make(0U);
  nalloc_page_descriptor descriptor{};
  if (!nalloc_page_descriptor_make_page_run(
          {first, NALLOC_CHUNK_PAGES, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED},
          &descriptor) ||
      !nalloc_descriptor_span_publish_checked(&layout_, first,
                                              NALLOC_CHUNK_PAGES, descriptor)) {
    state.SkipWithError("committed descriptor setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    bool committed = nalloc_descriptor_chunk_is_fully_committed(
        &layout_, nalloc_chunk_id_make(0U));
    benchmark::DoNotOptimize(committed);
    if (!committed) {
      state.SkipWithError("committed descriptor validation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * NALLOC_CHUNK_PAGES);
}

BENCHMARK_DEFINE_F(PageArenaFixture, described_run_allocate_release)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  const auto page_count = static_cast<std::uint16_t>(state.range(0));
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_page_id page = nalloc_page_id_invalid();
    nalloc_page_descriptor descriptor{};
    const bool allocated = nalloc_page_arena_allocate_run(&arena_, &layout_, 0U,
                                                          page_count, &page);
    const bool constructed =
        allocated && nalloc_page_descriptor_make_page_run(
                         {page, page_count, 0U}, &descriptor);
    const bool published =
        constructed &&
        nalloc_page_arena_publish_reserved_run(&arena_, &layout_, backend_,
                                               page, page_count, descriptor)
                .outcome == NALLOC_PAGE_ARENA_OK;
    const bool released =
        published && nalloc_page_arena_release_described_run_checked(
                         &arena_, &layout_, page, page_count);
    benchmark::DoNotOptimize(page.value);
    if (!released) {
      state.SkipWithError("described arena operation failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * page_count);
}

BENCHMARK_DEFINE_F(PageArenaFixture, retained_run_decommit_recommit)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  const auto page_count = static_cast<std::uint16_t>(state.range(0));
  nalloc_page_id first = nalloc_page_id_invalid();
  if (!nalloc_geometry_chunk_first_page_checked(
          &layout_.geometry, arena_.entries[0].chunk, &first)) {
    state.SkipWithError("retained run geometry failed");
    return;
  }
  const std::uintptr_t payload =
      nalloc_geometry_page_address_unchecked(&layout_.geometry, first);
  const std::size_t bytes = layout_.page_size * page_count;
  nalloc_page_descriptor descriptor{};
  const auto prepare_retained = [&] {
    return nalloc_page_arena_claim_run_checked(&arena_, &layout_, first,
                                               page_count) &&
           nalloc_vm_commit(backend_, payload, bytes) == NALLOC_VM_OK &&
           nalloc_page_descriptor_make_page_run(
               {first, page_count, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED},
               &descriptor) &&
           nalloc_page_arena_publish_prepared_run(&arena_, &layout_, first,
                                                  page_count, descriptor)
                   .outcome == NALLOC_PAGE_ARENA_OK &&
           nalloc_page_arena_release_described_run_checked(&arena_, &layout_,
                                                           first, page_count);
  };
  if (!prepare_retained()) {
    state.SkipWithError("retained run setup failed");
    return;
  }

  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_page_arena_result reclaimed = nalloc_page_arena_reclaim_retained_run(
        &arena_, &layout_, backend_, first, page_count);
    const bool restored =
        reclaimed.outcome == NALLOC_PAGE_ARENA_OK && prepare_retained();
    benchmark::DoNotOptimize(reclaimed);
    if (!restored) {
      state.SkipWithError("retained reclaim/recommit failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * page_count);
  state.counters["pages"] = static_cast<double>(page_count);
}

BENCHMARK_DEFINE_F(PageArenaFixture, retention_policy_no_work_scan)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  const auto chunk_count = static_cast<std::uint8_t>(state.range(0));
  while (arena_.chunk_count < chunk_count) {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    if (nalloc_page_arena_acquire_chunk(
            &arena_, nalloc_test_chunk_claim_directory(),
            nalloc_test_chunk_claim_groups(), benchmark_group_count, &layout_,
            backend_, 0U, arena_.chunk_count, benchmark_group_count, &chunk)
            .outcome != NALLOC_PAGE_ARENA_OK) {
      state.SkipWithError("policy scan chunk setup failed");
      return;
    }
    nalloc_page_id page = nalloc_page_id_invalid();
    nalloc_page_descriptor descriptor{};
    if (!nalloc_geometry_chunk_first_page_checked(&layout_.geometry, chunk,
                                                  &page) ||
        !nalloc_page_arena_claim_run_checked(&arena_, &layout_, page, 1U) ||
        !nalloc_page_descriptor_make_page_run({page, 1U, 0U}, &descriptor) ||
        nalloc_page_arena_publish_reserved_run(&arena_, &layout_, backend_,
                                               page, 1U, descriptor)
                .outcome != NALLOC_PAGE_ARENA_OK ||
        !nalloc_page_arena_release_described_run_checked(&arena_, &layout_,
                                                         page, 1U)) {
      state.SkipWithError("policy scan descriptor setup failed");
      return;
    }
  }
  const nalloc_retention_policy policy{NALLOC_RETENTION_OWNER_PAGE_CAPACITY,
                                       NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 1U,
                                       NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U};
  nalloc_retention_result result{};
  for (auto ignored : state) {
    static_cast<void>(ignored);
    result =
        nalloc_retention_reclaim_owner(&policy, &arena_, &layout_, backend_);
    benchmark::DoNotOptimize(result);
    if (result.outcome != NALLOC_RETENTION_NO_WORK) {
      state.SkipWithError("retention policy scan failed");
      break;
    }
  }
  state.counters["chunks"] = static_cast<double>(arena_.chunk_count);
  state.SetItemsProcessed(state.iterations() * arena_.chunk_count);
}

BENCHMARK_DEFINE_F(PageArenaFixture, retention_policy_whole_chunk_lifecycle)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform arena setup failed");
    return;
  }
  nalloc_page_id first = nalloc_page_id_invalid();
  if (!nalloc_geometry_chunk_first_page_checked(
          &layout_.geometry, arena_.entries[0].chunk, &first)) {
    state.SkipWithError("policy lifecycle geometry failed");
    return;
  }
  const std::uintptr_t payload =
      nalloc_geometry_page_address_unchecked(&layout_.geometry, first);
  const std::size_t bytes = layout_.page_size * NALLOC_CHUNK_PAGES;
  nalloc_page_descriptor descriptor{};
  const auto prepare_retained = [&] {
    return nalloc_page_arena_claim_run_checked(&arena_, &layout_, first,
                                               NALLOC_CHUNK_PAGES) &&
           nalloc_vm_commit(backend_, payload, bytes) == NALLOC_VM_OK &&
           nalloc_page_descriptor_make_page_run(
               {first, NALLOC_CHUNK_PAGES,
                NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED},
               &descriptor) &&
           nalloc_page_arena_publish_prepared_run(
               &arena_, &layout_, first, NALLOC_CHUNK_PAGES, descriptor)
                   .outcome == NALLOC_PAGE_ARENA_OK &&
           nalloc_page_arena_release_described_run_checked(
               &arena_, &layout_, first, NALLOC_CHUNK_PAGES);
  };
  if (!prepare_retained()) {
    state.SkipWithError("policy lifecycle retained setup failed");
    return;
  }
  const nalloc_retention_policy policy{0U, NALLOC_CHUNK_PAGES, 1U, 1U, 0U};
  nalloc_retention_result result{};
  for (auto ignored : state) {
    static_cast<void>(ignored);
    result =
        nalloc_retention_reclaim_owner(&policy, &arena_, &layout_, backend_);
    const bool restored =
        result.outcome == NALLOC_RETENTION_OK && prepare_retained();
    benchmark::DoNotOptimize(result);
    if (!restored) {
      state.SkipWithError("retention policy lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * NALLOC_CHUNK_PAGES);
}

BENCHMARK(claim_directory_select_release);
BENCHMARK(claim_directory_ceiling_empty);
BENCHMARK_REGISTER_F(PageArenaFixture, local_page_allocate_release);
BENCHMARK_REGISTER_F(PageArenaFixture, local_run_32_allocate_release);
BENCHMARK_REGISTER_F(PageArenaFixture, descriptor_span_publish_retire)
    ->Arg(1)
    ->Arg(8)
    ->Arg(32)
    ->Arg(NALLOC_CHUNK_PAGES);
BENCHMARK_REGISTER_F(PageArenaFixture, retained_span_state_capture)
    ->Arg(1)
    ->Arg(8)
    ->Arg(32)
    ->Arg(NALLOC_CHUNK_PAGES);
BENCHMARK_REGISTER_F(PageArenaFixture, fully_committed_chunk_validation);
BENCHMARK_REGISTER_F(PageArenaFixture, described_run_allocate_release)
    ->Arg(1)
    ->Arg(8)
    ->Arg(32)
    ->Arg(NALLOC_CHUNK_PAGES);
BENCHMARK_REGISTER_F(PageArenaFixture, retained_run_decommit_recommit)
    ->Arg(1)
    ->Arg(32)
    ->Arg(NALLOC_CHUNK_PAGES);
BENCHMARK_REGISTER_F(PageArenaFixture, retention_policy_no_work_scan)
    ->Arg(1)
    ->Arg(NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
BENCHMARK_REGISTER_F(PageArenaFixture, retention_policy_whole_chunk_lifecycle);

} // namespace
