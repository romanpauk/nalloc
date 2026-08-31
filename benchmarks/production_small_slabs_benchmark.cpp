#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <vector>

#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/small_slabs.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t benchmark_group_count = 1U;
constexpr std::uint32_t benchmark_owner_value = 61U;

bool reset_claim_plane() {
  return nalloc_test_chunk_claim_group_reset(0U, nalloc_chunk_id_make(0U),
                                             NALLOC_CHUNK_CLAIM_CAPACITY) &&
         nalloc_test_chunk_claim_directory_reset(0U, benchmark_group_count);
}

class SmallSlabsFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    size_class_ =
        nalloc_class_id_make(static_cast<std::uint8_t>(state.range(0)));
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_small_slabs_initialize(&slabs_) ||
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
        nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_, backend_,
                                         size_class_, 0U, &policy_, &object)
                .outcome == NALLOC_SMALL_SLAB_OK &&
        nalloc_small_slab_try_return_local(
            &layout_, nalloc_owner_token_make(benchmark_owner_value), object);
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      benchmark::DoNotOptimize(nalloc_small_slabs_retire_empty(
          &slabs_, &arena_, &layout_, size_class_));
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
  nalloc_small_slabs slabs_{};
  nalloc_small_slab_density_policy policy_{};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  bool ready_{};
};

BENCHMARK_DEFINE_F(SmallSlabsFixture, allocate_return)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform slab setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const bool allocated =
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class_, &address);
    benchmark::DoNotOptimize(address);
    if (!allocated) {
      state.SkipWithError("slab allocation failed");
      break;
    }
    nalloc_small_slabs_return_local(
        &slabs_, &layout_, size_class_,
        nalloc_small_slabs_page(&slabs_, size_class_), address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(SmallSlabsFixture, slow_reuse)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform slab setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const nalloc_small_slab_result allocated =
        nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_, backend_,
                                         size_class_, 0U, &policy_, &address);
    benchmark::DoNotOptimize(address);
    if (allocated.outcome != NALLOC_SMALL_SLAB_OK) {
      state.SkipWithError("slab slow reuse failed");
      break;
    }
    nalloc_small_slab_return_local(
        &layout_, size_class_, nalloc_small_slabs_page(&slabs_, size_class_),
        address);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(SmallSlabsFixture, retire_empty_pass_no_slabs)
(benchmark::State &state) {
  if (!ready_ ||
      !nalloc_small_slabs_retire_empty_pass(&slabs_, &arena_, &layout_)) {
    state.SkipWithError("empty retirement setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    bool retired =
        nalloc_small_slabs_retire_empty_pass(&slabs_, &arena_, &layout_);
    benchmark::DoNotOptimize(retired);
    if (!retired) {
      state.SkipWithError("empty retirement pass failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(SmallSlabsFixture, retire_remote_empty_current)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("remote-empty retirement setup failed");
    return;
  }
  const nalloc_owner_token peer =
      nalloc_owner_token_make(benchmark_owner_value + 1U);
  for (auto ignored : state) {
    static_cast<void>(ignored);
    state.PauseTiming();
    std::uintptr_t address = 0U;
    const nalloc_small_slab_result allocated =
        nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_, backend_,
                                         size_class_, 0U, &policy_, &address);
    const bool returned =
        allocated.outcome == NALLOC_SMALL_SLAB_OK &&
        nalloc_small_slab_try_return_remote(&layout_, peer, address);
    state.ResumeTiming();
    bool retired = returned && nalloc_small_slabs_retire_empty_pass(
                                   &slabs_, &arena_, &layout_);
    benchmark::DoNotOptimize(retired);
    if (!retired) {
      state.SkipWithError("remote-empty retirement failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(SmallSlabsFixture, release_one_empty_current)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("empty-current release setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    state.PauseTiming();
    if (!nalloc_page_id_is_valid(
            nalloc_small_slabs_page(&slabs_, size_class_))) {
      std::uintptr_t address = 0U;
      const nalloc_small_slab_result allocated =
          nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_, backend_,
                                           size_class_, 0U, &policy_, &address);
      if (allocated.outcome != NALLOC_SMALL_SLAB_OK ||
          !nalloc_small_slab_try_return_local(
              &layout_, nalloc_owner_token_make(benchmark_owner_value),
              address)) {
        state.SkipWithError("empty-current preparation failed");
        return;
      }
    }
    state.ResumeTiming();
    nalloc_small_slab_outcome released =
        nalloc_small_slabs_release_one_empty(&slabs_, &arena_, &layout_);
    benchmark::DoNotOptimize(released);
    if (released != NALLOC_SMALL_SLAB_OK) {
      state.SkipWithError("empty current was not released");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(SmallSlabsFixture, allocate_return)
    ->Arg(0)
    ->Arg(3)
    ->Arg(15)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);
BENCHMARK_REGISTER_F(SmallSlabsFixture, slow_reuse)->Arg(3);
BENCHMARK_REGISTER_F(SmallSlabsFixture, retire_empty_pass_no_slabs)->Arg(3);
BENCHMARK_REGISTER_F(SmallSlabsFixture, retire_remote_empty_current)->Arg(3);
BENCHMARK_REGISTER_F(SmallSlabsFixture, release_one_empty_current)
    ->Arg(0)
    ->Arg(NALLOC_SIZE_CLASS_COUNT - 1);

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
        !nalloc_small_slabs_initialize(&slabs_) ||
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
  nalloc_small_slabs slabs_{};
  nalloc_small_slab_density_policy policy_{};
  nalloc_page_id anchors_[NALLOC_PAGE_ARENA_CHUNK_CAPACITY]{};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  std::uint8_t chunk_count_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(DensityScanFixture, density)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform density scan setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    nalloc_small_slabs_density density{};
    const bool scanned = nalloc_small_slabs_density_scan(
        &arena_, &layout_, size_class_, nalloc_page_id_invalid(), &policy_,
        &density);
    benchmark::DoNotOptimize(density);
    if (!scanned) {
      state.SkipWithError("density scan failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * chunk_count_ *
                          NALLOC_CHUNK_PAGES);
}

BENCHMARK_REGISTER_F(DensityScanFixture, density)->Arg(1)->Arg(8);

class ReuseSelectionFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    size_class_ = nalloc_class_id_make(3U);
    const std::uint16_t slots =
        nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class_));
    policy_ = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U), false, 0U};
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_small_slabs_initialize(&slabs_) ||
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
        !fill_slab(queued_objects_, &queued_) ||
        !fill_slab(slab_objects_, &slab_)) {
      return;
    }
    ready_ = nalloc_small_slabs_try_return_local(
        &slabs_, &layout_, nalloc_owner_token_make(benchmark_owner_value),
        queued_objects_.back());
  }

  void TearDown(const benchmark::State &) override {
    if (ready_) {
      const nalloc_owner_token owner =
          nalloc_owner_token_make(benchmark_owner_value);
      for (std::size_t index = 0U; index + 1U < queued_objects_.size();
           ++index) {
        benchmark::DoNotOptimize(nalloc_small_slab_try_return_local(
            &layout_, owner, queued_objects_[index]));
      }
      for (const std::uintptr_t object : slab_objects_) {
        benchmark::DoNotOptimize(
            nalloc_small_slab_try_return_local(&layout_, owner, object));
      }
      benchmark::DoNotOptimize(nalloc_small_slab_retire_empty(
          &arena_, &layout_, size_class_, slab_));
      benchmark::DoNotOptimize(nalloc_small_slab_retire_empty(
          &arena_, &layout_, size_class_, queued_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

  bool fill_slab(std::vector<std::uintptr_t> &objects, nalloc_page_id *anchor) {
    std::uintptr_t object = 0U;
    if (nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_, backend_,
                                         size_class_, 0U, &policy_, &object)
            .outcome != NALLOC_SMALL_SLAB_OK) {
      return false;
    }
    objects.push_back(object);
    *anchor = nalloc_small_slabs_page(&slabs_, size_class_);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class_, &object)) {
      objects.push_back(object);
    }
    return true;
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_small_slabs slabs_{};
  nalloc_small_slab_density_policy policy_{};
  std::vector<std::uintptr_t> queued_objects_;
  std::vector<std::uintptr_t> slab_objects_;
  nalloc_page_id queued_{nalloc_page_id_invalid()};
  nalloc_page_id slab_{nalloc_page_id_invalid()};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  bool ready_{};
};

BENCHMARK_DEFINE_F(ReuseSelectionFixture, reuse_and_reset)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform reuse selection setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    std::uintptr_t address = 0U;
    const nalloc_small_slab_result selected =
        nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_, nullptr,
                                         size_class_, 0U, &policy_, &address);
    benchmark::DoNotOptimize(address);
    if (selected.outcome != NALLOC_SMALL_SLAB_OK) {
      state.SkipWithError("reuse selection failed");
      break;
    }
    nalloc_small_slab_return_local(&layout_, size_class_, queued_, address);
    nalloc_small_slabs_publish(&slabs_, size_class_, slab_);
    const std::uint32_t old_self = queued_.value + 1U;
    const std::uint32_t remote_poll_page = queued_.value + 1U;
    std::memcpy(nalloc_small_slab_local_record(&layout_, queued_)->padding,
                &old_self, sizeof(old_self));
    std::memcpy(nalloc_small_slab_local_record(&layout_, slab_)->padding,
                &remote_poll_page, sizeof(remote_poll_page));
    slabs_.reuse_tail[size_class_.value] = queued_;
    slabs_.policy_word = UINT64_C(0);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(ReuseSelectionFixture, reuse_and_reset);

class ReuseQueueFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    reuse_count_ = static_cast<std::size_t>(state.range(0));
    size_class_ =
        nalloc_class_id_make(static_cast<std::uint8_t>(state.range(1)));
    const std::uint16_t slots =
        nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class_));
    policy_ = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U), false, 0U};
    if (backend_ == nullptr || reuse_count_ < 2U || !reset_claim_plane() ||
        !nalloc_small_slabs_initialize(&slabs_) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(
            &arena_, nalloc_owner_token_make(benchmark_owner_value))) {
      return;
    }
    const nalloc_size_class_record *const record =
        nalloc_size_class_record_for(size_class_);
    const std::size_t governed_pages =
        (reuse_count_ + 1U) * static_cast<std::size_t>(record->slab_pages);
    const std::size_t chunk_count =
        (governed_pages + NALLOC_CHUNK_PAGES - 1U) / NALLOC_CHUNK_PAGES;
    if (chunk_count > NALLOC_PAGE_ARENA_CHUNK_CAPACITY) {
      return;
    }
    for (std::size_t entry = 0U; entry < chunk_count; ++entry) {
      nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
      if (nalloc_page_arena_acquire_chunk(
              &arena_, nalloc_test_chunk_claim_directory(),
              nalloc_test_chunk_claim_groups(), benchmark_group_count, &layout_,
              backend_, 0U, static_cast<std::uint16_t>(entry),
              benchmark_group_count, &chunk)
              .outcome != NALLOC_PAGE_ARENA_OK) {
        return;
      }
    }
    objects_.resize(reuse_count_ + 1U);
    anchors_.resize(reuse_count_ + 1U, nalloc_page_id_invalid());
    for (std::size_t index = 0U; index < objects_.size(); ++index) {
      if (!fill_slab(index)) {
        return;
      }
    }
    parking_anchor_ = anchors_.back();
    ready_ = true;
  }

  void TearDown(const benchmark::State &) override {
    if (ready_ && !objects_returned_) {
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

  bool fill_slab(std::size_t index) {
    std::uintptr_t object = 0U;
    if (nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_, backend_,
                                         size_class_, 0U, &policy_, &object)
            .outcome != NALLOC_SMALL_SLAB_OK) {
      return false;
    }
    objects_[index].push_back(object);
    anchors_[index] = nalloc_small_slabs_page(&slabs_, size_class_);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class_, &object)) {
      objects_[index].push_back(object);
    }
    return true;
  }

  void reset_queue() {
    nalloc_small_slabs_publish(&slabs_, size_class_, parking_anchor_);
    for (std::size_t index = 0U; index < reuse_count_; ++index) {
      const std::uint32_t next =
          anchors_[(index + 1U) % reuse_count_].value + 1U;
      std::memcpy(
          nalloc_small_slab_local_record(&layout_, anchors_[index])->padding,
          &next, sizeof(next));
    }
    const std::uint32_t remote_poll_page = anchors_.front().value + 1U;
    std::memcpy(
        nalloc_small_slab_local_record(&layout_, parking_anchor_)->padding,
        &remote_poll_page, sizeof(remote_poll_page));
    slabs_.reuse_tail[size_class_.value] = anchors_[reuse_count_ - 1U];
    slabs_.policy_word &= ~(UINT64_C(1) << size_class_.value);
  }

  bool prepare_empty_current_chain() {
    const nalloc_owner_token owner =
        nalloc_owner_token_make(benchmark_owner_value);
    for (const auto &slab_objects : objects_) {
      for (const std::uintptr_t object : slab_objects) {
        if (!nalloc_small_slab_try_return_local(&layout_, owner, object)) {
          return false;
        }
      }
    }
    objects_returned_ = true;
    return true;
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_small_slabs slabs_{};
  nalloc_small_slab_density_policy policy_{};
  std::vector<std::vector<std::uintptr_t>> objects_;
  std::vector<nalloc_page_id> anchors_;
  nalloc_page_id parking_anchor_{nalloc_page_id_invalid()};
  nalloc_class_id size_class_{nalloc_class_id_invalid()};
  std::size_t reuse_count_{};
  bool ready_{};
  bool objects_returned_{};
};

BENCHMARK_DEFINE_F(ReuseQueueFixture, remote_queue_poll)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform reuse-queue setup failed");
    return;
  }
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class_);
  for (auto ignored : state) {
    static_cast<void>(ignored);
    if (!nalloc_small_slabs_poll_remote(
            &slabs_, &arena_, &layout_, size_class_,
            nalloc_small_slabs_refill_poll_pages(record))) {
      state.SkipWithError("reuse-queue polling failed");
      return;
    }
    benchmark::DoNotOptimize(slabs_.reuse_tail[size_class_.value]);
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_DEFINE_F(ReuseQueueFixture, reorder_and_consume)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("platform reuse-queue setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    state.PauseTiming();
    reset_queue();
    for (std::size_t index = 0U; index < reuse_count_; ++index) {
      nalloc_small_slabs_return_local(&slabs_, &layout_, size_class_,
                                      anchors_[index], objects_[index].back());
    }
    state.ResumeTiming();

    for (std::size_t index = 0U; index < reuse_count_; ++index) {
      std::uintptr_t address = 0U;
      const nalloc_small_slab_result selected =
          nalloc_small_slabs_allocate_transition(&slabs_, &arena_, &layout_,
                                                 nullptr, size_class_, 0U,
                                                 &policy_, &address);
      benchmark::DoNotOptimize(address);
      if (selected.outcome != NALLOC_SMALL_SLAB_OK) {
        state.SkipWithError("reuse-queue selection failed");
        return;
      }
    }
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(reuse_count_));
}

BENCHMARK_DEFINE_F(ReuseQueueFixture, retire_empty_pass_live_queue)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("live retirement-queue setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    bool scanned =
        nalloc_small_slabs_retire_empty_pass(&slabs_, &arena_, &layout_);
    benchmark::DoNotOptimize(scanned);
    if (!scanned) {
      state.SkipWithError("live retirement-queue scan failed");
      break;
    }
  }
  state.counters["slabs"] = static_cast<double>(reuse_count_ + 1U);
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(reuse_count_ + 1U));
}

BENCHMARK_DEFINE_F(ReuseQueueFixture, retire_empty_current_chain)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("empty retirement-chain setup failed");
    return;
  }
  for (auto ignored : state) {
    static_cast<void>(ignored);
    if (!prepare_empty_current_chain()) {
      state.SkipWithError("empty retirement-chain preparation failed");
      return;
    }
    const auto begin = std::chrono::steady_clock::now();
    bool retired =
        nalloc_small_slabs_retire_empty_pass(&slabs_, &arena_, &layout_);
    const auto end = std::chrono::steady_clock::now();
    state.SetIterationTime(std::chrono::duration<double>(end - begin).count());
    benchmark::DoNotOptimize(retired);
    if (!retired ||
        !nalloc_slab_ref_is_exhausted(slabs_.slab[size_class_.value])) {
      state.SkipWithError("empty retirement-chain pass failed");
      return;
    }
  }
  state.counters["slabs"] = static_cast<double>(reuse_count_ + 1U);
  state.SetItemsProcessed(static_cast<std::int64_t>(reuse_count_ + 1U));
}

BENCHMARK_REGISTER_F(ReuseQueueFixture, remote_queue_poll)
    ->Args({2, 3})
    ->Args({8, 3})
    ->Args({32, 3});

BENCHMARK_REGISTER_F(ReuseQueueFixture, reorder_and_consume)
    ->Args({2, 3})
    ->Args({8, 3})
    ->Args({32, 3})
    ->Args({2, NALLOC_SIZE_CLASS_COUNT - 1})
    ->Args({8, NALLOC_SIZE_CLASS_COUNT - 1})
    ->Args({32, NALLOC_SIZE_CLASS_COUNT - 1});

BENCHMARK_REGISTER_F(ReuseQueueFixture, retire_empty_pass_live_queue)
    ->Args({2, 3})
    ->Args({32, 3})
    ->Args({1023, 3})
    ->Args({4095, 0});

BENCHMARK_REGISTER_F(ReuseQueueFixture, retire_empty_current_chain)
    ->Args({127, NALLOC_SIZE_CLASS_COUNT - 1})
    ->Iterations(1)
    ->UseManualTime();

} // namespace
