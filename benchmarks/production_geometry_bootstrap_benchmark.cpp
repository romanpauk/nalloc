#include <benchmark/benchmark.h>

#include "nalloc/internal/geometry_bootstrap.h"

namespace {

void production_geometry_bootstrap(benchmark::State &state,
                                   nalloc_geometry_profile profile) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  for (auto iteration : state) {
    static_cast<void>(iteration);
    nalloc_geometry_layout layout{};
    if (nalloc_geometry_layout_bootstrap(backend, profile, &layout) !=
        NALLOC_VM_OK) {
      if (nalloc_geometry_layout_has_reservations(&layout)) {
        (void)nalloc_geometry_layout_release(backend, &layout);
      }
      state.SkipWithError("geometry bootstrap failed");
      break;
    }
    if (nalloc_geometry_layout_release(backend, &layout) != NALLOC_VM_OK) {
      state.SkipWithError("geometry release failed");
      break;
    }
  }
}

BENCHMARK_CAPTURE(production_geometry_bootstrap, g16, NALLOC_GEOMETRY_G16);
BENCHMARK_CAPTURE(production_geometry_bootstrap, g1, NALLOC_GEOMETRY_G1);

} // namespace
