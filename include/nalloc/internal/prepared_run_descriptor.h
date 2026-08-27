#ifndef NALLOC_INTERNAL_PREPARED_RUN_DESCRIPTOR_H
#define NALLOC_INTERNAL_PREPARED_RUN_DESCRIPTOR_H

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/prepared_run.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Active-range preparation proved this descriptor record accessible and
 * RETAINED. The repeated path publishes one immutable run-start value. */
static NALLOC_ALWAYS_INLINE void
nalloc_prepared_run_descriptor_publish_unchecked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    uint32_t page_count, size_t requested_size) {
  const uintptr_t address =
      nalloc_geometry_descriptor_unchecked(&layout->geometry, first_page);
  const nalloc_page_descriptor descriptor =
      nalloc_page_descriptor_make_prepared_run_unchecked(
          page_count, requested_size, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  *(nalloc_page_descriptor *)address = descriptor;
}

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_prepared_run_range_is_retained(const nalloc_geometry_layout *layout,
                                      nalloc_page_id first_page,
                                      uint32_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_prepared_run_descriptor_resolve(const nalloc_geometry_layout *layout,
                                       nalloc_page_id first_page,
                                       nalloc_page_descriptor *descriptor);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_prepared_run_descriptor_retire_checked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    nalloc_page_descriptor expected);

/* The live route, exact base, and owner-local rewind were already established.
 * Repeated local LIFO free restores only the external start descriptor. */
static NALLOC_ALWAYS_INLINE void
nalloc_prepared_run_descriptor_retire_unchecked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page) {
  const uintptr_t address =
      nalloc_geometry_descriptor_unchecked(&layout->geometry, first_page);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  *(nalloc_page_descriptor *)address = nalloc_page_descriptor_retained();
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif
