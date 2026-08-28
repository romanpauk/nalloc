#ifndef NALLOC_INTERNAL_PREPARED_RUN_DESCRIPTOR_H
#define NALLOC_INTERNAL_PREPARED_RUN_DESCRIPTOR_H

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/prepared_run.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Preparation or a checked metadata boundary proves this dense record page
 * accessible. All descriptor paths share this arithmetic mapping. */
static NALLOC_ALWAYS_INLINE nalloc_page_descriptor *
nalloc_prepared_run_descriptor_record_unchecked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page) {
  const uintptr_t address =
      nalloc_geometry_descriptor_unchecked(&layout->geometry, first_page);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_page_descriptor *)address;
}

/* Active-range preparation proved this descriptor record accessible and
 * RETAINED. The repeated path publishes one immutable run-start value. */
static NALLOC_ALWAYS_INLINE void
nalloc_prepared_run_descriptor_publish_unchecked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    uint32_t page_count, size_t requested_size) {
  const nalloc_page_descriptor descriptor =
      nalloc_page_descriptor_make_prepared_run_unchecked(
          page_count, requested_size, NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED);
  *nalloc_prepared_run_descriptor_record_unchecked(layout, first_page) =
      descriptor;
}

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_prepared_run_range_is_retained(const nalloc_geometry_layout *layout,
                                      nalloc_page_id first_page,
                                      uint32_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_prepared_run_descriptor_resolve(const nalloc_geometry_layout *layout,
                                       nalloc_page_id first_page,
                                       nalloc_page_descriptor *descriptor);
/* Semantic validation only; caller separately proves record accessibility. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_prepared_run_descriptor_is_valid(const nalloc_geometry_layout *layout,
                                        nalloc_page_id first_page,
                                        nalloc_page_descriptor descriptor);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_prepared_run_descriptor_retire_checked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    nalloc_page_descriptor expected);

/* The live route, exact base, and owner-local rewind were already established.
 * Repeated local LIFO free restores only the external start descriptor. */
static NALLOC_ALWAYS_INLINE void
nalloc_prepared_run_descriptor_retire_unchecked(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page) {
  *nalloc_prepared_run_descriptor_record_unchecked(layout, first_page) =
      nalloc_page_descriptor_retained();
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif
