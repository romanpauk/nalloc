#ifndef NALLOC_INTERNAL_RETURNED_RUN_H
#define NALLOC_INTERNAL_RETURNED_RUN_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/run_head.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_RETURNED_RUN_CHAIN_CAPACITY UINT16_C(2048)

typedef bool (*nalloc_returned_run_resolve_fn)(void *context,
                                               nalloc_page_id page,
                                               nalloc_run_head_record **record);

typedef struct {
  nalloc_returned_run_resolve_fn resolve;
  void *context;
} nalloc_returned_run_source;

typedef uint8_t nalloc_returned_run_outcome;

#define NALLOC_RETURNED_RUN_OK UINT8_C(0)
#define NALLOC_RETURNED_RUN_INVALID UINT8_C(1)
#define NALLOC_RETURNED_RUN_CORRUPT UINT8_C(2)
#define NALLOC_RETURNED_RUN_QUARANTINED UINT8_C(3)

typedef struct {
  uint16_t reclaimed_count;
  nalloc_returned_run_outcome outcome;
  uint8_t reserved;
} nalloc_returned_run_result;

#if defined(__cplusplus)
static_assert(NALLOC_RETURNED_RUN_CHAIN_CAPACITY ==
              NALLOC_PAGE_ARENA_CHUNK_CAPACITY * NALLOC_CHUNK_PAGES /
                  NALLOC_RUN_HEAD_MIN_PAGES);
static_assert(sizeof(nalloc_returned_run_result) == 4U);
#else
_Static_assert(NALLOC_RETURNED_RUN_CHAIN_CAPACITY ==
                   NALLOC_PAGE_ARENA_CHUNK_CAPACITY * NALLOC_CHUNK_PAGES /
                       NALLOC_RUN_HEAD_MIN_PAGES,
               "returned chain covers the complete owner arena");
_Static_assert(sizeof(nalloc_returned_run_result) == 4U,
               "returned-run result remains compact");
#endif

/* The caller exclusively owns an acquire-detached chain and has established
 * that the arena's referenced chunk/descriptor metadata is accessible.
 * Resolve must return the accessible external run-head record for an exact
 * compact page ID. The first pass validates the complete bounded chain without
 * mutation; the second retires descriptors and returns owner-local page bits.
 */
NALLOC_NOINLINE NALLOC_COLD nalloc_returned_run_result
nalloc_returned_run_reclaim_chain(nalloc_page_arena *arena,
                                  const nalloc_geometry_layout *layout,
                                  nalloc_returned_run_source source,
                                  nalloc_page_id first_run);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
