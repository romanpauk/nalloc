#ifndef NALLOC_INTERNAL_SLAB_CURSOR_H
#define NALLOC_INTERNAL_SLAB_CURSOR_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/id.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_SLAB_CURSOR_SLOT_COUNT_MAX UINT32_C(262144)

/* Owner-local contiguous page-slot cursor. Zero initialization is exhausted
 * and safely transfers to the transition before next_slot is consumed. */
typedef struct {
  nalloc_page_id next_slot;
  uint32_t available_slots;
} nalloc_slab_cursor;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_slab_cursor) == 8U);
#else
_Static_assert(sizeof(nalloc_slab_cursor) == 8U,
               "one slab cursor remains two compact words");
#endif

/* The transition established a nonzero slot count, bounded one-past page ID,
 * and available_slots <= the production ceiling. False is the sole active
 * epoch exhaustion signal. */
static NALLOC_ALWAYS_INLINE bool
nalloc_slab_cursor_take(nalloc_slab_cursor *cursor, uint32_t slot_count,
                        nalloc_page_id *first_slot) {
  const uint32_t available = cursor->available_slots;
  if (!NALLOC_LIKELY(slot_count <= available)) {
    return false;
  }
  const nalloc_page_id first = cursor->next_slot;
  cursor->next_slot.value += slot_count;
  cursor->available_slots = available - slot_count;
  *first_slot = first;
  return true;
}

/* High-to-low specialization. Preparation stores the exclusive upper bound
 * in next_slot and proves that subtracting any accepted slot_count is safe. */
static NALLOC_ALWAYS_INLINE bool
nalloc_slab_cursor_take_high(nalloc_slab_cursor *cursor, uint32_t slot_count,
                             nalloc_page_id *first_slot) {
  const uint32_t available = cursor->available_slots;
  if (!NALLOC_LIKELY(slot_count <= available)) {
    return false;
  }
  cursor->next_slot.value -= slot_count;
  cursor->available_slots = available - slot_count;
  *first_slot = cursor->next_slot;
  return true;
}

/* A valid owner-local allocation may restore the cursor when it is exactly the
 * most recently consumed slot range from this slab. */
static NALLOC_ALWAYS_INLINE bool nalloc_slab_cursor_restore_last(
    nalloc_slab_cursor *cursor, nalloc_page_id slab_first, uint32_t slab_slots,
    nalloc_page_id first_slot, uint32_t slot_count) {
  const uint32_t next_offset = cursor->next_slot.value - slab_first.value;
  if (!NALLOC_LIKELY(next_offset <= slab_slots &&
                     first_slot.value + slot_count ==
                         cursor->next_slot.value)) {
    return false;
  }
  cursor->next_slot = first_slot;
  cursor->available_slots += slot_count;
  return true;
}

/* Valid-live-pointer routing proves that this range was consumed by the
 * cursor and that restoring its compact page count cannot overflow. */
static NALLOC_ALWAYS_INLINE bool
nalloc_slab_cursor_restore_high(nalloc_slab_cursor *cursor,
                                nalloc_page_id first_slot,
                                uint32_t slot_count) {
  if (!NALLOC_LIKELY(first_slot.value == cursor->next_slot.value)) {
    return false;
  }
  cursor->next_slot.value += slot_count;
  cursor->available_slots += slot_count;
  return true;
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif
