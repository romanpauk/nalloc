#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/page_container.h"

namespace {

class PageContainerFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    page_count_ = static_cast<std::uint32_t>(state.range(0));
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || page_count_ == 0U ||
        page_count_ > NALLOC_PAGE_CONTAINER_PAGES ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK) {
      return;
    }
    first_ = nalloc_page_id_make(0U);
    ready_ = nalloc_page_container_prepare(&layout_, backend_,
                                           nalloc_owner_token_make(1U), first_,
                                           NALLOC_PAGE_CONTAINER_PAGES)
                 .outcome == NALLOC_METADATA_TRANSACTION_READY;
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
  nalloc_page_id first_{nalloc_page_id_invalid()};
  std::uint32_t page_count_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(PageContainerFixture, reserve_return)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("page container setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_page_range range{};
    const bool reserved = nalloc_page_container_reserve(
        &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, page_count_, 1U, true,
        &range);
    benchmark::DoNotOptimize(range);
    const bool returned =
        reserved && nalloc_page_container_return(
                        &layout_, first_, NALLOC_PAGE_CONTAINER_PAGES, range);
    if (!returned) {
      state.SkipWithError("page container lifecycle failed");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations());
}

BENCHMARK_REGISTER_F(PageContainerFixture, reserve_return)
    ->Arg(1)
    ->Arg(4)
    ->Arg(32)
    ->Arg(64)
    ->Arg(512);

} // namespace
