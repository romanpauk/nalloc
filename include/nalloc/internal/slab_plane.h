#ifndef NALLOC_INTERNAL_SLAB_PLANE_H
#define NALLOC_INTERNAL_SLAB_PLANE_H

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_transaction.h"
#include "nalloc/internal/slab.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  nalloc_slab_head *head;
  nalloc_slab_local_returns *local;
  nalloc_slab_remote_returns *remote;
} nalloc_slab_plane_records;

static inline nalloc_slab_head *
nalloc_slab_head_record(const nalloc_geometry_layout *layout,
                        nalloc_page_id anchor) {
  const uintptr_t address =
      layout->bases[NALLOC_GEOMETRY_REGION_PAGE_RANGE] +
      (uintptr_t)anchor.value *
          (uintptr_t)NALLOC_GEOMETRY_PAGE_RANGE_RECORD_BYTES;
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_slab_head *)address;
}

static inline nalloc_slab_local_returns *
nalloc_slab_local_record(const nalloc_geometry_layout *layout,
                         nalloc_page_id anchor) {
  const uintptr_t address =
      layout->bases[NALLOC_GEOMETRY_REGION_LOCAL] +
      (uintptr_t)anchor.value * (uintptr_t)NALLOC_GEOMETRY_LOCAL_RECORD_BYTES;
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_slab_local_returns *)address;
}

static inline nalloc_slab_remote_returns *
nalloc_slab_remote_record(const nalloc_geometry_layout *layout,
                          nalloc_page_id anchor) {
  const uintptr_t address =
      layout->bases[NALLOC_GEOMETRY_REGION_REMOTE] +
      (uintptr_t)anchor.value * (uintptr_t)NALLOC_GEOMETRY_REMOTE_RECORD_BYTES;
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_slab_remote_returns *)address;
}

/* Preparation or a validating publication boundary proves all three record
 * pages accessible. This is the sole direct slab anchor-to-record mapping;
 * validating resolution additionally proves bounds, commitment, and canonical
 * state. */
static inline nalloc_slab_plane_records
nalloc_slab_plane_records_at(const nalloc_geometry_layout *layout,
                             nalloc_page_id anchor) {
  const nalloc_slab_plane_records records = {
      nalloc_slab_head_record(layout, anchor),
      nalloc_slab_local_record(layout, anchor),
      nalloc_slab_remote_record(layout, anchor),
  };
  return records;
}

#if UINTPTR_MAX == UINT64_MAX
#if defined(__cplusplus)
static_assert(sizeof(nalloc_slab_plane_records) == 24U);
#else
_Static_assert(sizeof(nalloc_slab_plane_records) == 24U,
               "slab plane outputs remain transient pointers");
#endif
#endif

/* Commits the dense 32-byte head plus local/remote shadow records without
 * publishing a slab head. Geometry retains the historical RUN region name;
 * production initialization and lifecycle are owned entirely by slab.
 * The owning transaction completes payload work before publish. */
NALLOC_NOINLINE NALLOC_COLD nalloc_metadata_transaction_result
nalloc_slab_plane_prepare(const nalloc_geometry_layout *layout,
                          const nalloc_vm_backend *backend,
                          nalloc_page_id anchor, nalloc_owner_token owner,
                          nalloc_slab_plane_records *records);

/* Initializes local/remote state and writes the immutable head last. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_plane_publish(const nalloc_geometry *geometry,
                          nalloc_page_id anchor, nalloc_owner_token owner,
                          uint32_t generation, uint16_t slot_count,
                          uint8_t flags, nalloc_slab_plane_records records);

/* Validating resolution for untrusted/cold boundaries. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_plane_resolve(const nalloc_geometry_layout *layout,
                          nalloc_page_id anchor,
                          nalloc_slab_plane_records *records);

/* Caller removed every route and proved both return lanes empty. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_slab_plane_restore(nalloc_slab_plane_records records);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
