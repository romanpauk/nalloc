#ifndef NALLOC_INTERNAL_PAGE_ARENA_H
#define NALLOC_INTERNAL_PAGE_ARENA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/chunk_claim_directory.h"
#include "nalloc/internal/chunk_lifecycle.h"
#include "nalloc/internal/descriptor.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/id.h"
#include "nalloc/internal/vm.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_PAGE_ARENA_CHUNK_CAPACITY UINT8_C(8)
#define NALLOC_PAGE_ARENA_BYTES ((size_t)UINT32_C(80))

typedef struct {
  nalloc_chunk_id chunk;
  uint32_t generation;
} nalloc_page_arena_entry;

typedef struct {
  nalloc_owner_token owner;
  uint8_t chunk_count;
  uint8_t cursor;
  uint8_t described_chunk_mask;
  uint8_t reserved;
  nalloc_page_arena_entry entries[NALLOC_PAGE_ARENA_CHUNK_CAPACITY];
  uint8_t padding[8];
} nalloc_page_arena;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_page_arena_entry) == 8U);
static_assert(sizeof(nalloc_page_arena) == NALLOC_PAGE_ARENA_BYTES);
#else
_Static_assert(sizeof(nalloc_page_arena_entry) == 8U,
               "arena entries are compact ID/generation pairs");
_Static_assert(sizeof(nalloc_page_arena) == NALLOC_PAGE_ARENA_BYTES,
               "owner-local arena has a fixed footprint");
#endif

typedef uint8_t nalloc_page_arena_outcome;

#define NALLOC_PAGE_ARENA_OK UINT8_C(0)
#define NALLOC_PAGE_ARENA_NO_CAPACITY UINT8_C(1)
#define NALLOC_PAGE_ARENA_UNAVAILABLE UINT8_C(2)
#define NALLOC_PAGE_ARENA_SKIPPED UINT8_C(3)
#define NALLOC_PAGE_ARENA_RETRYABLE UINT8_C(4)
#define NALLOC_PAGE_ARENA_QUARANTINED UINT8_C(5)
#define NALLOC_PAGE_ARENA_INVALID UINT8_C(6)

typedef struct {
  nalloc_page_arena_outcome outcome;
  nalloc_vm_status operation_status;
} nalloc_page_arena_result;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_page_arena_result) == 2U);
#else
_Static_assert(sizeof(nalloc_page_arena_result) == 2U,
               "arena slow-path results remain compact");
#endif

bool nalloc_page_arena_initialize(nalloc_page_arena *arena,
                                  nalloc_owner_token owner);

/* These owner-only operations mutate ordinary chunk bitmaps. Search wraps
 * once from start_entry and never touches payload memory. */
bool nalloc_page_arena_allocate_run(nalloc_page_arena *arena,
                                    const nalloc_geometry_layout *layout,
                                    uint8_t start_entry, uint16_t page_count,
                                    nalloc_page_id *first_page);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_claim_run_checked(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);
bool nalloc_page_arena_release_run_checked(nalloc_page_arena *arena,
                                           const nalloc_geometry_layout *layout,
                                           nalloc_page_id first_page,
                                           uint16_t page_count);

/* Prepares the external descriptor page and captures the physical state of an
 * exclusively reserved logical run. It never returns the logical pages or
 * performs payload VM work. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_prepare_reserved_run(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, nalloc_page_id first_page,
    uint16_t page_count, nalloc_descriptor_span_free_state *state);

/* The matching prepare operation has returned OK. These owner-only operations
 * either publish a complete live descriptor span or terminally mark the exact
 * logical reservation unavailable after uncertain payload VM work. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_publish_prepared_run(nalloc_page_arena *arena,
                                       const nalloc_geometry_layout *layout,
                                       nalloc_page_id first_page,
                                       uint16_t page_count,
                                       nalloc_page_descriptor descriptor);

/* Best-effort density policy hook. After descriptor publication fills a
 * complete accessible chunk, advise its huge-page-aligned payload interior at
 * most once per chunk ownership lifecycle. It never changes allocation
 * correctness and returns UNSUPPORTED when the chunk is not eligible. */
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_page_arena_advise_huge_if_full(nalloc_page_arena *arena,
                                      const nalloc_geometry_layout *layout,
                                      const nalloc_vm_backend *backend,
                                      nalloc_page_id page);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_quarantine_reserved_run(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);

/* Compatibility composition of prepare plus publish. Retryable preparation
 * failure returns the logical run; uncertain/terminal failure retains it. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_publish_reserved_run(nalloc_page_arena *arena,
                                       const nalloc_geometry_layout *layout,
                                       const nalloc_vm_backend *backend,
                                       nalloc_page_id first_page,
                                       uint16_t page_count,
                                       nalloc_page_descriptor descriptor);

/* The owner validates and clears the complete descriptor span before returning
 * the logical pages. This is slab/run lifecycle work, not object free. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_arena_release_described_run_checked(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);

/* Owner-exclusive Phase 6 eager reclamation. The exact all-RETAINED run is
 * removed from logical selection before one batched payload decommit. Success
 * republishes UNUSED and returns the logical pages; uncertain VM failure
 * publishes QUARANTINED and keeps the exact claim unavailable. No payload byte
 * is accessed. Policy chooses when and which retained run to reclaim. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_reclaim_retained_run(nalloc_page_arena *arena,
                                       const nalloc_geometry_layout *layout,
                                       const nalloc_vm_backend *backend,
                                       nalloc_page_id first_page,
                                       uint16_t page_count);

/* The head lifecycle must already exclude return publishers. Growth requires
 * the adjacent suffix to have been claimed; shrink releases its suffix only
 * after the complete descriptor replacement succeeds. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_resize_described_run_checked(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t old_page_count,
    nalloc_page_descriptor old_descriptor, uint16_t new_page_count,
    nalloc_page_descriptor new_descriptor);

/* Read-only returned-run preflight. The span must be an allocated page-run,
 * not a slab, in one of this exact owner's described chunks. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_arena_described_page_run_is_canonical(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);

/* Refill claims one chunk and publishes its lifecycle only after its external
 * page bitmap is committed and initialized. It never polls another owner. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_acquire_chunk(
    nalloc_page_arena *arena, nalloc_chunk_claim_directory *directory,
    nalloc_chunk_claim_group *groups, uint32_t group_count,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    uint32_t start_group, uint16_t start_local, uint32_t attempt_budget,
    nalloc_chunk_id *acquired_chunk);

/* Only a completely free chunk can retire. The arena removes its local entry
 * before lifecycle/claim publication makes the chunk selectable again. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_retire_empty(nalloc_page_arena *arena, uint8_t entry_index,
                               nalloc_chunk_claim_directory *directory,
                               nalloc_chunk_claim_group *groups,
                               uint32_t group_count,
                               const nalloc_geometry_layout *layout);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_arena_structure_is_canonical(const nalloc_page_arena *arena,
                                         const nalloc_geometry_layout *layout);

NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_arena_is_canonical(const nalloc_page_arena *arena,
                               const nalloc_geometry_layout *layout);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
