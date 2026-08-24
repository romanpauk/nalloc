#include <cstdint>

#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/owner_recovery.h"
#include "test-support/abandoned_sets.h"
#include "test-support/chunk_claim_groups.h"
#include "test-support/owned_chunk_manifests.h"
#include "test-support/owner_registry_records.h"

namespace {

constexpr std::uint32_t recovery_group_count = 4U;
constexpr std::uint16_t recovery_record_count = 4U;
constexpr std::uint16_t recovery_slot = 2U;

bool no_returned_run(void *, nalloc_page_id, nalloc_run_head_record **) {
  return false;
}

bool reset_recovery_claim_plane() {
  for (std::uint32_t group = 0U; group < recovery_group_count; ++group) {
    if (!nalloc_test_chunk_claim_group_reset(
            group, nalloc_chunk_id_make(group * NALLOC_CHUNK_CLAIM_CAPACITY),
            NALLOC_CHUNK_CLAIM_CAPACITY)) {
      return false;
    }
  }
  return nalloc_test_chunk_claim_directory_reset(0U, recovery_group_count);
}

class OwnerRecoveryFixture : public benchmark::Fixture {
public:
  void SetUp(const benchmark::State &state) override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_recovery_claim_plane() ||
        !nalloc_test_owner_registry_record_range_reset(0U,
                                                       recovery_record_count) ||
        !nalloc_test_abandoned_set_reset(0U) ||
        !nalloc_test_owned_chunk_manifest_reset(recovery_slot) ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_owner_registry_activate(
            nalloc_test_owner_registry_record(recovery_slot), recovery_slot,
            &owner_) != NALLOC_OWNER_REGISTRY_OK ||
        !nalloc_page_arena_initialize(&arena_, owner_)) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    ready_ = nalloc_page_arena_acquire_chunk(
                 &arena_, nalloc_test_chunk_claim_directory(),
                 nalloc_test_chunk_claim_groups(), recovery_group_count,
                 &layout_, backend_, 0U, 0U, recovery_group_count, &chunk)
                 .outcome == NALLOC_PAGE_ARENA_OK;
    if (ready_ && state.range(0) != 0) {
      nalloc_page_id page = nalloc_page_id_invalid();
      nalloc_page_descriptor descriptor{};
      ready_ =
          nalloc_page_arena_allocate_run(&arena_, &layout_, 0U, 1U, &page) &&
          nalloc_page_descriptor_make_page_run({page, 1U, 0U}, &descriptor) &&
          nalloc_page_arena_publish_reserved_run(&arena_, &layout_, backend_,
                                                 page, 1U, descriptor)
                  .outcome == NALLOC_PAGE_ARENA_OK;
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
  nalloc_owner_token owner_{};
  bool ready_{};
};

BENCHMARK_DEFINE_F(OwnerRecoveryFixture, stable_domain_handoff)
(benchmark::State &state) {
  if (!ready_) {
    state.SkipWithError("owner recovery setup failed");
    return;
  }
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_page_arena restored{};
    nalloc_owner_token adopted{};
    const nalloc_owner_recovery_result abandoned =
        nalloc_owner_recovery_abandon(
            nalloc_test_abandoned_set(0U), nalloc_test_owned_chunk_manifest(0U),
            nalloc_test_owner_registry_record(0U), recovery_record_count,
            &arena_, &layout_, owner_);
    nalloc_owner_recovery_result recovered =
        abandoned == NALLOC_OWNER_RECOVERY_OK
            ? nalloc_owner_recovery_try_adopt(
                  nalloc_test_abandoned_set(0U),
                  nalloc_test_owned_chunk_manifest(0U),
                  nalloc_test_owner_registry_record(0U), recovery_record_count,
                  {no_returned_run, nullptr}, &layout_, 0U, 1U, &restored,
                  &adopted)
            : NALLOC_OWNER_RECOVERY_INVALID;
    benchmark::DoNotOptimize(recovered);
    benchmark::DoNotOptimize(restored);
    if (recovered != NALLOC_OWNER_RECOVERY_OK ||
        adopted.value != owner_.value) {
      state.SkipWithError("owner recovery handoff failed");
      break;
    }
    arena_ = restored;
  }
}

BENCHMARK_REGISTER_F(OwnerRecoveryFixture, stable_domain_handoff)
    ->ArgName("described")
    ->Arg(0)
    ->Arg(1);

} // namespace
