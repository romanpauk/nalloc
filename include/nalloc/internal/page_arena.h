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
#include "nalloc/internal/page_bitmap.h"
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
  uint8_t isolated_chunk_mask;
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
bool nalloc_page_arena_allocate_range(nalloc_page_arena *arena,
                                      const nalloc_geometry_layout *layout,
                                      uint8_t start_entry, uint16_t page_count,
                                      nalloc_page_id *first_page);
/* Isolated chunks remain owned by this arena but are excluded from ordinary
 * run allocation. A suballocator may use the same owner-only chunk bitmap
 * through allocate_isolated_range and try_release_range. Isolation and
 * restoration require a completely free chunk. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_arena_isolate_empty_chunk(nalloc_page_arena *arena,
                                      const nalloc_geometry_layout *layout,
                                      uint8_t entry_index);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_arena_restore_isolated_chunk(nalloc_page_arena *arena,
                                         const nalloc_geometry_layout *layout,
                                         uint8_t entry_index);
/* Failure cleanup for a terminally unavailable complete chunk. No available
 * page may become ordinarily selectable when isolation is removed. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_release_terminal_isolation(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    uint8_t entry_index);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_page_arena_try_isolated_entry(const nalloc_page_arena *arena,
                                     nalloc_chunk_id chunk,
                                     uint8_t *entry_index);
/* Owner-only lifecycle inspection for an isolated suballocator. The returned
 * bitmap remains external metadata and is valid only while the arena keeps the
 * exact entry isolated. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_try_isolated_bitmap(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    uint8_t entry_index, nalloc_chunk_page_bitmap **bitmap);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_allocate_isolated_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    uint8_t start_entry, uint16_t minimum_pages, nalloc_page_id *first_page,
    uint16_t *page_count, uint8_t *entry_index);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_try_claim_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_reserved_range_is_canonical(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);
bool nalloc_page_arena_try_release_range(nalloc_page_arena *arena,
                                         const nalloc_geometry_layout *layout,
                                         nalloc_page_id first_page,
                                         uint16_t page_count);

/* Prepares the external descriptor page and captures the physical state of an
 * exclusively reserved logical run. It never returns the logical pages or
 * performs payload VM work. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_prepare_reserved_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, nalloc_page_id first_page,
    uint16_t page_count, nalloc_descriptor_span_free_state *state);

/* Owner-exclusive preparation of one completely free ordinary chunk. The
 * transaction claims every logical page, prepares its external descriptors,
 * commits one complete payload range when any page is fresh, publishes the
 * whole range RETAINED, and only then restores logical availability. It does
 * not touch payload bytes or choose a huge-page policy. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_retain_free_chunk(nalloc_page_arena *arena,
                                    const nalloc_geometry_layout *layout,
                                    const nalloc_vm_backend *backend,
                                    uint8_t entry_index,
                                    nalloc_page_id *first_page);

/* The matching prepare operation has returned OK. These owner-only operations
 * either publish a complete live descriptor span or terminally mark the exact
 * logical reservation unavailable after uncertain payload VM work. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_publish_slot_range(nalloc_page_arena *arena,
                                     const nalloc_geometry_layout *layout,
                                     nalloc_page_id first_page,
                                     uint16_t page_count,
                                     nalloc_page_descriptor descriptor);

/* Best-effort density policy hook. After descriptor publication fills a
 * complete accessible chunk, or while one owner has retained the complete
 * free chunk, advise its huge-page-aligned payload interior
 * at most once per ownership lifecycle. Partially assigned page ranges are not
 * eligible. It never changes allocation correctness. */
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_page_arena_advise_huge_if_full(nalloc_page_arena *arena,
                                      const nalloc_geometry_layout *layout,
                                      const nalloc_vm_backend *backend,
                                      nalloc_page_id page);
/* Best-effort equivalent for an isolated suballocator. The caller has just
 * completed one fallible commit transaction for the full isolated chunk and
 * has not yet returned any page to its bitmap. No descriptor interpretation
 * is required because publication of the suballocator head follows this
 * transaction. */
NALLOC_NOINLINE NALLOC_COLD nalloc_vm_status
nalloc_page_arena_advise_huge_isolated_committed(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, uint8_t entry_index);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_quarantine_reserved_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);

/* The owner validates and clears the complete descriptor span before returning
 * the logical pages. This is slab/run lifecycle work, not object free. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_page_arena_try_release_described_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count);

/* Owner-exclusive Phase 6 eager reclamation. The exact all-RETAINED run is
 * removed from logical selection before one batched payload decommit. Success
 * republishes UNUSED and returns the logical pages; uncertain VM failure
 * publishes QUARANTINED and keeps the exact claim unavailable. No payload byte
 * is accessed. Policy chooses when and which retained run to reclaim. */
NALLOC_NOINLINE NALLOC_COLD nalloc_page_arena_result
nalloc_page_arena_reclaim_retained_range(nalloc_page_arena *arena,
                                         const nalloc_geometry_layout *layout,
                                         const nalloc_vm_backend *backend,
                                         nalloc_page_id first_page,
                                         uint16_t page_count);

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
