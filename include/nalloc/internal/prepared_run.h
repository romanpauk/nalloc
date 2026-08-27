#ifndef NALLOC_INTERNAL_PREPARED_RUN_H
#define NALLOC_INTERNAL_PREPARED_RUN_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_PREPARED_RUN_PAGE_COUNT_MAX UINT32_C(262144)

/* Owner-local prepared contiguous page range. Zero initialization is exhausted
 * and safely transfers to the transition before next_page is consumed. */
typedef struct {
  nalloc_page_id next_page;
  uint32_t remaining_pages;
} nalloc_prepared_run;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_prepared_run) == 8U);
#else
_Static_assert(sizeof(nalloc_prepared_run) == 8U,
               "one prepared page range remains two compact words");
#endif

/* Preparation established nonzero page_count, a bounded one-past page ID, and
 * remaining_pages <= the production ceiling. False is the sole prepared-epoch
 * exhaustion signal. */
static NALLOC_ALWAYS_INLINE bool
nalloc_prepared_run_consume_unchecked(nalloc_prepared_run *run,
                                      uint32_t page_count,
                                      nalloc_page_id *first_page) {
  const uint32_t remaining = run->remaining_pages;
  if (!NALLOC_LIKELY(page_count <= remaining)) {
    return false;
  }
  const nalloc_page_id first = run->next_page;
  run->next_page.value += page_count;
  run->remaining_pages = remaining - page_count;
  *first_page = first;
  return true;
}

/* A valid owner-local allocation may rewind the cursor when it is exactly the
 * most recently consumed run from this prepared container. */
static NALLOC_ALWAYS_INLINE bool nalloc_prepared_run_try_rewind_unchecked(
    nalloc_prepared_run *run, nalloc_page_id container_first,
    uint32_t container_pages, nalloc_page_id first_page, uint32_t page_count) {
  const uint32_t next_offset = run->next_page.value - container_first.value;
  if (!NALLOC_LIKELY(next_offset <= container_pages &&
                     first_page.value + page_count == run->next_page.value)) {
    return false;
  }
  run->next_page = first_page;
  run->remaining_pages += page_count;
  return true;
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif
