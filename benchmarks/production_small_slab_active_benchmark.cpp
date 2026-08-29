#include <array>
#include <cstdint>
#include <vector>

#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/small_slab_active.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t benchmark_group_count = 1U;
constexpr std::uint32_t benchmark_owner_value = 61U;

bool reset_claim_plane() {
  return nalloc_test_chunk_claim_group_reset(0U, nalloc_chunk_id_make(0U),
                                             NALLOC_CHUNK_CLAIM_CAPACITY) &&
         nalloc_test_chunk_claim_directory_reset(0U, benchmark_group_count);
}

class SmallSlabActiveFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    size_class_ =
        nalloc_class_id_make(static_cast<std::uint8_t>(state.range(0)));
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_small_slab_active_table_initialize(&table_) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(
            &arena_, nalloc_owner_token_make(benchmark_owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    std::uintptr_t object = 0U;
    const std::uint16_t slots =
        nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class_));
    policy_ = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U), false, 0U};
    ready_ =
        nalloc_page_arena_acquire_chunk(
            &arena_, nalloc_test_chunk_claim_directory(),
            nalloc_test_chunk_claim_groups(), benchmark_group_count, &layout_,
            backend_, 0U, 0U, benchmark_group_count, &chunk)
                .outcome == NALLOC_PAGE_ARENA_OK &&
        nalloc_small_slab_active_allocate_slow(&table_, &arena_, &layout_,
                                               backend_, size_class_, 0U,
                                               &policy_, &object)
                .outcome == NALLOC_SMALL_SLAB_OK &&
        nalloc_small_slab_try_return_local(
            &layout_, nalloc_owner_token_make(benchmark_owner_value), object);
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      benchmark::DoNotOptimize(nalloc_small_slab_active_retire_empty(
          &table_, &arena_, &layout_, size_class_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_small_slab_active_table table_{};
  nalloc_small_slab_density_policy policy_{};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  bool ready_{};
};

BENCHMARK_DEFINE_F(SmallSlabActiveFixture, allocate_return)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform active slab setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const bool allocated = nalloc_small_slab_active_allocate(
        &table_, &layout_, size_class_, &address);
    benchmark::DoNotOptimize(address);
    if (!allocated) {
      state.SkipWithError("active slab allocation failed");
      break;
    }
    nalloc_small_slab_active_return_local(
        &table_, &layout_, size_class_,
        nalloc_small_slab_active_page(&table_, size_class_), address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(SmallSlabActiveFixture, slow_reuse)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform active slab setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const nalloc_small_slab_result allocated =
        nalloc_small_slab_active_allocate_slow(&table_, &arena_, &layout_,
                                               backend_, size_class_, 0U,
                                               &policy_, &address);
    benchmark::DoNotOptimize(address);
    if (allocated.outcome != NALLOC_SMALL_SLAB_OK) {
      state.SkipWithError("active slab slow reuse failed");
      break;
    }
    nalloc_small_slab_return_local(
        &layout_, size_class_,
        nalloc_small_slab_active_page(&table_, size_class_), address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallSlabActiveFixture, allocate_return)
    ->Arg(0)
    ->Arg(3)
    ->Arg(15)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);
BENCHMARK_REGISTER_F(SmallSlabActiveFixture, slow_reuse)->Arg(3);

class DensityScanFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    chunk_count_ = static_cast<std::uint8_t>(state.range(0));
    size_class_ = nalloc_class_id_make(3U);
    const std::uint16_t slots =
        nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class_));
    policy_ = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U), false, 0U};
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_small_slab_active_table_initialize(&table_) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(
            &arena_, nalloc_owner_token_make(benchmark_owner_value))) {
      return;
    }
    for (std::uint8_t entry = 0U; entry < chunk_count_; ++entry) {
      nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
      if (nalloc_page_arena_acquire_chunk(
              &arena_, nalloc_test_chunk_claim_directory(),
              nalloc_test_chunk_claim_groups(), benchmark_group_count, &layout_,
              backend_, 0U, entry, benchmark_group_count, &chunk)
              .outcome != NALLOC_PAGE_ARENA_OK) {
        return;
      }
    }
    for (std::uint8_t entry = 0U; entry < chunk_count_; ++entry) {
      nalloc_page_id anchor = nalloc_page_id_invalid();
      if (nalloc_small_slab_create(&arena_, &layout_, backend_, size_class_,
                                   entry, &anchor)
              .outcome != NALLOC_SMALL_SLAB_OK) {
        return;
      }
      anchors_[entry] = anchor;
    }
    ready_ = true;
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      for (std::uint8_t entry = 0U; entry < chunk_count_; ++entry) {
        benchmark::DoNotOptimize(nalloc_small_slab_retire_empty(
            &arena_, &layout_, size_class_, anchors_[entry]));
      }
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_small_slab_active_table table_{};
  nalloc_small_slab_density_policy policy_{};
  nalloc_page_id anchors_[NALLOC_PAGE_ARENA_CHUNK_CAPACITY]{};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  std::uint8_t chunk_count_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(DensityScanFixture, candidates)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform density scan setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_small_slab_active_candidates candidates{};
    const bool scanned = nalloc_small_slab_active_candidates_scan(
        &arena_, &layout_, size_class_, nalloc_page_id_invalid(), &policy_,
        &candidates);
    benchmark::DoNotOptimize(candidates);
    if (!scanned) {
      state.SkipWithError("density candidate scan failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * chunk_count_ *
                          NALLOC_CHUNK_PAGES);
}

BENCHMARK_REGISTER_F(DensityScanFixture, candidates)->Arg(1)->Arg(8);

BENCHMARK_DEFINE_F(DensityScanFixture, remote_poll_no_pending)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform remote poll setup failed");
    return;
  }
  const auto page_budget = static_cast<std::uint16_t>(state.range(1));
  for (auto ignored : state) {
    static_cast<void>(ignored);
    if (!nalloc_small_slab_active_poll_remote(&table_, &arena_, &layout_,
                                              page_budget)) {
      state.SkipWithError("remote poll failed");
      break;
    }
    benchmark::DoNotOptimize(table_.policy_word);
  }
  state.SetItemsProcessed(state.iterations() * page_budget);
}

BENCHMARK_REGISTER_F(DensityScanFixture, remote_poll_no_pending)
    ->Args({1, 1})
    ->Args({1, 8})
    ->Args({1, 32})
    ->Args({8, static_cast<std::int64_t>(
                   NALLOC_SMALL_SLAB_ACTIVE_REMOTE_CURSOR_CAPACITY)});

class UpperSmallPollFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    size_class_ = nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT - 1U);
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_small_slab_active_table_initialize(&table_) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(
            &arena_, nalloc_owner_token_make(benchmark_owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    if (nalloc_page_arena_acquire_chunk(
            &arena_, nalloc_test_chunk_claim_directory(),
            nalloc_test_chunk_claim_groups(), benchmark_group_count, &layout_,
            backend_, 0U, 0U, benchmark_group_count, &chunk)
            .outcome != NALLOC_PAGE_ARENA_OK) {
      return;
    }
    for (std::size_t index = 0U; index < anchors_.size(); ++index) {
      if (nalloc_small_slab_create(&arena_, &layout_, backend_, size_class_, 0U,
                                   &anchors_[index])
              .outcome != NALLOC_SMALL_SLAB_OK) {
        return;
      }
    }
    ready_ = true;
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      for (const nalloc_page_id anchor : anchors_) {
        benchmark::DoNotOptimize(nalloc_small_slab_retire_empty(
            &arena_, &layout_, size_class_, anchor));
      }
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_small_slab_active_table table_{};
  std::array<nalloc_page_id, NALLOC_CHUNK_PAGES / 32U> anchors_{};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  bool ready_{};
};

BENCHMARK_DEFINE_F(UpperSmallPollFixture, remote_poll_dense_slab_span)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("upper-small remote poll setup failed");
    return;
  }
  constexpr std::uint16_t page_budget = 32U;
  for (auto ignored : state) {
    static_cast<void>(ignored);
    if (!nalloc_small_slab_active_poll_remote(&table_, &arena_, &layout_,
                                              page_budget)) {
      state.SkipWithError("upper-small remote poll failed");
      break;
    }
    benchmark::DoNotOptimize(table_.policy_word);
  }
  state.SetItemsProcessed(state.iterations() * page_budget);
}

BENCHMARK_REGISTER_F(UpperSmallPollFixture, remote_poll_dense_slab_span);

class HintSelectionFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    size_class_ = nalloc_class_id_make(3U);
    const std::uint16_t slots =
        nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class_));
    policy_ = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U), false, 0U};
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_small_slab_active_table_initialize(&table_) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(
            &arena_, nalloc_owner_token_make(benchmark_owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    if (nalloc_page_arena_acquire_chunk(
            &arena_, nalloc_test_chunk_claim_directory(),
            nalloc_test_chunk_claim_groups(), benchmark_group_count, &layout_,
            backend_, 0U, 0U, benchmark_group_count, &chunk)
                .outcome != NALLOC_PAGE_ARENA_OK ||
        !fill_active(old_objects_, &old_) ||
        !fill_active(current_objects_, &current_)) {
      return;
    }
    ready_ = nalloc_small_slab_active_try_return_local(
        &table_, &layout_, nalloc_owner_token_make(benchmark_owner_value),
        old_objects_.back());
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      const nalloc_owner_token owner =
          nalloc_owner_token_make(benchmark_owner_value);
      for (std::size_t index = 0U; index + 1U < old_objects_.size(); ++index) {
        benchmark::DoNotOptimize(nalloc_small_slab_try_return_local(
            &layout_, owner, old_objects_[index]));
      }
      for (const std::uintptr_t object : current_objects_) {
        benchmark::DoNotOptimize(
            nalloc_small_slab_try_return_local(&layout_, owner, object));
      }
      benchmark::DoNotOptimize(nalloc_small_slab_retire_empty(
          &arena_, &layout_, size_class_, current_));
      benchmark::DoNotOptimize(
          nalloc_small_slab_retire_empty(&arena_, &layout_, size_class_, old_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

  bool fill_active(std::vector<std::uintptr_t> &objects,
                   nalloc_page_id *anchor) {
    std::uintptr_t object = 0U;
    if (nalloc_small_slab_active_allocate_slow(&table_, &arena_, &layout_,
                                               backend_, size_class_, 0U,
                                               &policy_, &object)
            .outcome != NALLOC_SMALL_SLAB_OK) {
      return false;
    }
    objects.push_back(object);
    *anchor = nalloc_small_slab_active_page(&table_, size_class_);
    while (nalloc_small_slab_active_allocate(&table_, &layout_, size_class_,
                                             &object)) {
      objects.push_back(object);
    }
    return true;
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_small_slab_active_table table_{};
  nalloc_small_slab_density_policy policy_{};
  std::vector<std::uintptr_t> old_objects_;
  std::vector<std::uintptr_t> current_objects_;
  nalloc_page_id old_{nalloc_page_id_invalid()};
  nalloc_page_id current_{nalloc_page_id_invalid()};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  bool ready_{};
};

BENCHMARK_DEFINE_F(HintSelectionFixture, select_and_reset)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform candidate selection setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const nalloc_small_slab_result selected =
        nalloc_small_slab_active_allocate_slow(&table_, &arena_, &layout_,
                                               nullptr, size_class_, 0U,
                                               &policy_, &address);
    benchmark::DoNotOptimize(address);
    if (selected.outcome != NALLOC_SMALL_SLAB_OK) {
      state.SkipWithError("candidate selection failed");
      break;
    }
    nalloc_small_slab_return_local(&layout_, size_class_, old_, address);
    nalloc_small_slab_active_publish(&table_, size_class_, current_);
    table_.candidate_head[size_class_.value] = old_;
    table_.policy_word = UINT64_C(0);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(HintSelectionFixture, select_and_reset);

class CandidateChainFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    candidate_count_ = static_cast<std::size_t>(state.range(0));
    size_class_ =
        nalloc_class_id_make(static_cast<std::uint8_t>(state.range(1)));
    const std::uint16_t slots =
        nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class_));
    policy_ = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U), false, 0U};
    if (backend_ == nullptr || candidate_count_ < 2U || !reset_claim_plane() ||
        !nalloc_small_slab_active_table_initialize(&table_) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(
            &arena_, nalloc_owner_token_make(benchmark_owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    if (nalloc_page_arena_acquire_chunk(
            &arena_, nalloc_test_chunk_claim_directory(),
            nalloc_test_chunk_claim_groups(), benchmark_group_count, &layout_,
            backend_, 0U, 0U, benchmark_group_count, &chunk)
            .outcome != NALLOC_PAGE_ARENA_OK) {
      return;
    }
    objects_.resize(candidate_count_ + 1U);
    anchors_.resize(candidate_count_ + 1U, nalloc_page_id_invalid());
    for (std::size_t index = 0U; index < objects_.size(); ++index) {
      if (!fill_active(index)) {
        return;
      }
    }
    parking_anchor_ = anchors_.back();
    ready_ = true;
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      const nalloc_owner_token owner =
          nalloc_owner_token_make(benchmark_owner_value);
      for (const auto &slab_objects : objects_) {
        for (const std::uintptr_t object : slab_objects) {
          benchmark::DoNotOptimize(
              nalloc_small_slab_try_return_local(&layout_, owner, object));
        }
      }
      for (const nalloc_page_id anchor : anchors_) {
        benchmark::DoNotOptimize(nalloc_small_slab_retire_empty(
            &arena_, &layout_, size_class_, anchor));
      }
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

  bool fill_active(std::size_t index) {
    std::uintptr_t object = 0U;
    if (nalloc_small_slab_active_allocate_slow(&table_, &arena_, &layout_,
                                               backend_, size_class_, 0U,
                                               &policy_, &object)
            .outcome != NALLOC_SMALL_SLAB_OK) {
      return false;
    }
    objects_[index].push_back(object);
    anchors_[index] = nalloc_small_slab_active_page(&table_, size_class_);
    while (nalloc_small_slab_active_allocate(&table_, &layout_, size_class_,
                                             &object)) {
      objects_[index].push_back(object);
    }
    return true;
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_small_slab_active_table table_{};
  nalloc_small_slab_density_policy policy_{};
  std::vector<std::vector<std::uintptr_t>> objects_;
  std::vector<nalloc_page_id> anchors_;
  nalloc_page_id parking_anchor_{nalloc_page_id_invalid()};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  std::size_t candidate_count_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(CandidateChainFixture, reorder_and_consume)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform candidate-chain setup failed");
    return;
  }
  const std::uint64_t class_bit = UINT64_C(1) << size_class_.value;
  for (auto ignored : state) {
    static_cast<void>(ignored);
    state.PauseTiming();
    nalloc_small_slab_active_publish(&table_, size_class_, parking_anchor_);
    table_.candidate_head[size_class_.value] = nalloc_page_id_invalid();
    table_.policy_word &= ~class_bit;
    for (std::size_t index = 0U; index < candidate_count_; ++index) {
      nalloc_small_slab_active_return_local(&table_, &layout_, size_class_,
                                            anchors_[index],
                                            objects_[index].back());
    }
    state.ResumeTiming();

    for (std::size_t index = 0U; index < candidate_count_; ++index) {
      std::uintptr_t address = 0U;
      const nalloc_small_slab_result selected =
          nalloc_small_slab_active_allocate_transition(
              &table_, &arena_, &layout_, nullptr, size_class_, 0U, &policy_,
              &address);
      benchmark::DoNotOptimize(address);
      if (selected.outcome != NALLOC_SMALL_SLAB_OK) {
        state.SkipWithError("candidate-chain selection failed");
        return;
      }
    }
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(candidate_count_));
}

BENCHMARK_REGISTER_F(CandidateChainFixture, reorder_and_consume)
    ->Args({2, 3})
    ->Args({8, 3})
    ->Args({32, 3})
    ->Args({2, NALLOC_SIZE_CLASS_COUNT - 1})
    ->Args({8, NALLOC_SIZE_CLASS_COUNT - 1})
    ->Args({32, NALLOC_SIZE_CLASS_COUNT - 1});

} // namespace
