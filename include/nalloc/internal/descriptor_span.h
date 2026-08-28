#ifndef NALLOC_INTERNAL_DESCRIPTOR_SPAN_H
#define NALLOC_INTERNAL_DESCRIPTOR_SPAN_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_transaction.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_DESCRIPTOR_SPAN_CAPACITY UINT16_C(512)

#if defined(__cplusplus)
static_assert(NALLOC_DESCRIPTOR_SPAN_CAPACITY == NALLOC_CHUNK_PAGES);
#else
_Static_assert(NALLOC_DESCRIPTOR_SPAN_CAPACITY == NALLOC_CHUNK_PAGES,
               "descriptor spans are bounded by one payload chunk");
#endif

/* Baseline spans stay in one chunk and therefore in one native descriptor
 * page. Validation performs no metadata access. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_span_is_valid(const nalloc_geometry_layout *layout,
                                nalloc_page_id first_page, uint16_t page_count,
                                nalloc_page_descriptor descriptor);

/* Makes the span's descriptor page accessible through the shared
 * skip-don't-wait metadata transaction. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_descriptor_span_prepare(const nalloc_geometry_layout *layout,
                               const nalloc_vm_backend *backend,
                               nalloc_owner_token owner,
                               nalloc_page_id first_page, uint16_t page_count);

/* Prepare must have returned READY and the logical span must be reserved by
 * this owner. State capture accepts only fresh/unused and retained pages.
 * Publish replaces either free state. Retire requires an exact live match and
 * derives fresh versus retained from the live descriptor's COMMITTED flag.
 * Each transition validates the complete span before mutation. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_descriptor_span_try_free_state(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    uint16_t page_count, nalloc_descriptor_span_free_state *state);
/* The caller owns a complete reserved span and has successfully committed its
 * payload. This converts only free UNUSED/RETAINED descriptors to RETAINED;
 * complete validation precedes mutation. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_span_try_mark_retained(const nalloc_geometry_layout *layout,
                                         nalloc_page_id first_page,
                                         uint16_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_descriptor_span_try_publish(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    uint16_t page_count, nalloc_page_descriptor descriptor);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_descriptor_span_try_retire(
    const nalloc_geometry_layout *layout, nalloc_page_id first_page,
    uint16_t page_count, nalloc_page_descriptor expected);
/* The owning page arena has removed an all-RETAINED free span from logical
 * selection before physical decommit. Success publishes fresh/inaccessible
 * UNUSED state; an uncertain VM failure publishes terminal QUARANTINED state.
 */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_span_try_finish_decommit(const nalloc_geometry_layout *layout,
                                           nalloc_page_id first_page,
                                           uint16_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_span_try_abort_decommit(const nalloc_geometry_layout *layout,
                                          nalloc_page_id first_page,
                                          uint16_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_span_try_quarantine(const nalloc_geometry_layout *layout,
                                      nalloc_page_id first_page,
                                      uint16_t page_count);

/* The caller establishes that this chunk's descriptor metadata page is
 * committed and remains accessible. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_chunk_is_unused(const nalloc_geometry_layout *layout,
                                  nalloc_chunk_id chunk);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_chunk_is_inactive(const nalloc_geometry_layout *layout,
                                    nalloc_chunk_id chunk);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_chunk_is_fully_committed(const nalloc_geometry_layout *layout,
                                           nalloc_chunk_id chunk);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_descriptor_chunk_is_canonical(const nalloc_geometry_layout *layout,
                                     nalloc_chunk_id chunk);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
