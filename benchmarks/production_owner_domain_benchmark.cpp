#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/owner_domain.h"

namespace {

class OwnerDomainFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &) override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK) {
      return;
    }
    ready_ = nalloc_node_pool_bootstrap(
                 backend_, &layout_,
                 {0U, 1U, 0U, NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX}, &pool_)
                 .outcome == NALLOC_NODE_POOL_BOOTSTRAP_READY;
  }

  void TearDown(const benchmark::State &) override {
    if (nalloc_node_pool_has_reservation(&pool_)) {
      benchmark::DoNotOptimize(nalloc_node_pool_release(backend_, &pool_));
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      benchmark::DoNotOptimize(
          nalloc_geometry_layout_release(backend_, &layout_));
    }
  }

protected:
  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(OwnerDomainFixture,
                   register_close)(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("owner-domain setup failed");
    return;
  }
  std::uint16_t start_local = 0U;
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_owner_domain domain{};
    nalloc_owner_domain_result registered =
        nalloc_owner_domain_register(&pool_, &layout_, start_local, &domain);
    nalloc_owner_domain_result closed =
        registered == NALLOC_OWNER_DOMAIN_OK
            ? nalloc_owner_domain_close(&pool_, &layout_, &domain)
            : NALLOC_OWNER_DOMAIN_INVALID;
    benchmark::DoNotOptimize(registered);
    benchmark::DoNotOptimize(closed);
    start_local = static_cast<std::uint16_t>(
        (start_local + 1U) % NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX);
  }
}

BENCHMARK_REGISTER_F(OwnerDomainFixture, register_close);

} // namespace
