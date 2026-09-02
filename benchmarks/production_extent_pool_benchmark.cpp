#include <array>
#include <cstddef>
#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/extent_pool.h"

namespace {

constexpr std::size_t maximum_g1_class_extents = 2816U;

struct ClaimedExtent {
  nalloc_extent_group_id group{};
  nalloc_page_id page{};
};

class ExtentPoolFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    held_count_ = 0U;
    ready_ = false;
    exhausted_ = false;
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK) {
      return;
    }
    ready_ = nalloc_extent_pool_bootstrap(backend_, &layout_, &pool_).outcome ==
             NALLOC_EXTENT_POOL_BOOTSTRAP_PUBLISHED;
    if (!ready_ || state.range(0) == 0) {
      return;
    }

    const nalloc_extent_class_id extent_class = nalloc_extent_class_id_make(0U);
    const std::size_t expected =
        nalloc_extent_partition_class_spans[NALLOC_GEOMETRY_G1][0U]
            .extent_count;
    if (expected > held_.size()) {
      return;
    }
    while (held_count_ < expected) {
      nalloc_extent_id extent = nalloc_extent_id_invalid();
      nalloc_extent_group_id group = nalloc_extent_group_id_invalid();
      nalloc_page_id page = nalloc_page_id_invalid();
      if (!nalloc_extent_pool_try_claim(
              &pool_, extent_class, nalloc_extent_group_id_make(0U),
              nalloc_extent_id_make(0U), &group, &extent, &page)) {
        break;
      }
      held_[held_count_++] = {group, page};
    }
    nalloc_extent_id extent = nalloc_extent_id_invalid();
    nalloc_extent_group_id group = nalloc_extent_group_id_invalid();
    nalloc_page_id page = nalloc_page_id_invalid();
    exhausted_ = held_count_ == expected &&
                 !nalloc_extent_pool_try_claim(
                     &pool_, extent_class, nalloc_extent_group_id_make(0U),
                     nalloc_extent_id_make(0U), &group, &extent, &page);
  }

  void TearDown(const benchmark::State &) override {
    const nalloc_extent_class_id extent_class = nalloc_extent_class_id_make(0U);
    for (std::size_t index = 0U; index < held_count_; ++index) {
      benchmark::DoNotOptimize(nalloc_extent_pool_try_release_extent(
          &pool_, extent_class, held_[index].group, held_[index].page));
    }
    if (nalloc_extent_pool_has_reservation(&pool_)) {
      benchmark::DoNotOptimize(nalloc_extent_pool_release(backend_, &pool_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_extent_pool pool_{};
  std::array<ClaimedExtent, maximum_g1_class_extents> held_{};
  std::size_t held_count_{};
  bool ready_{};
  bool exhausted_{};
};

BENCHMARK_DEFINE_F(ExtentPoolFixture, claim_release)(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("extent-pool setup failed");
    return;
  }
  nalloc_extent_id hint = nalloc_extent_id_make(0U);
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_extent_group_id group = nalloc_extent_group_id_invalid();
    nalloc_extent_id extent = nalloc_extent_id_invalid();
    nalloc_page_id page = nalloc_page_id_invalid();
    bool claimed = nalloc_extent_pool_try_claim(
        &pool_, nalloc_extent_class_id_make(0U),
        nalloc_extent_group_id_make(0U), hint, &group, &extent, &page);
    bool released =
        claimed && nalloc_extent_pool_try_release_extent(
                       &pool_, nalloc_extent_class_id_make(0U), group, page);
    benchmark::DoNotOptimize(released);
    hint = nalloc_extent_id_make(
        static_cast<std::uint16_t>((extent.value + 1U) % 256U));
  }
}

BENCHMARK_REGISTER_F(ExtentPoolFixture, claim_release)->Arg(0);

BENCHMARK_DEFINE_F(ExtentPoolFixture, exhausted_class_scan)
(benchmark::State &state) {
  if (!ready_ || !exhausted_) {
    state.SkipWithError("extent-pool exhaustion setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_extent_group_id group = nalloc_extent_group_id_invalid();
    nalloc_extent_id extent = nalloc_extent_id_invalid();
    nalloc_page_id page = nalloc_page_id_invalid();
    bool claimed = nalloc_extent_pool_try_claim(
        &pool_, nalloc_extent_class_id_make(0U),
        nalloc_extent_group_id_make(0U), nalloc_extent_id_make(0U), &group,
        &extent, &page);
    benchmark::DoNotOptimize(claimed);
  }
}

BENCHMARK_REGISTER_F(ExtentPoolFixture, exhausted_class_scan)->Arg(1);

} // namespace
