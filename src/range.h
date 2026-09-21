#ifndef NALLOC_RANGE_H
#define NALLOC_RANGE_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* Internal experiment API: arrays cover capacity units and start at zero.
 * The owner alone calls take/give/collect. Remote threads only call post.
 * The owner supplies its occupancy map explicitly; it need not store a pointer.
 * Geometry and array addresses stay fixed until every allocation is returned.
 * length == NULL means fixed slots: take must request exactly one unit.
 * Otherwise only length[first] is written, never lengths of interior units.
 * A successful take returns a unit index; failure returns capacity.
 * Give/post require a live allocation start, exactly once per allocation.
 * Call na_span_init after zeroing the maps and setting geometry. Fixed spans
 * with 1..64 slots store their free bits in hint and never access used, which
 * may be NULL. Fixed spans with 65..4096 slots keep used exact and cache the
 * free bits of one word, window, in hint; zero hint means that word is
 * exhausted, and refill moves the window. Unused tail bits stay occupied.
 * Otherwise hint is a scan prefix: preceding words are full. Only the owner
 * changes this state.
 * The caller initializes the atomic words and verifies they are lock-free.
 * origin is the base address in units, modulo alignment. Aligned search
 * chooses first such that (origin + first) % alignment == 0.
 */
/* Bit-run helpers shared by the range engine and the page provider. */
static inline uint64_t na_mask(uint32_t count) { /* Low count bits, 0..64. */
  return count == 0 ? 0 : UINT64_MAX >> (64U - count);
}
static inline uint32_t na_part(uint32_t first, uint32_t count) {
  uint32_t room = 64U - first % 64U; /* Units of the run in first's word. */
  return count < room ? count : room;
}
static inline uint64_t na_run(uint32_t first, uint32_t count) {
  return na_mask(count) << (first % 64U); /* The run's bits in that word. */
}

typedef struct {
  _Atomic uint64_t *returned;
  uint32_t *length;
  uint32_t capacity;
  uint32_t window;
  uint64_t hint;
} na_span;

void na_span_init(na_span *span, uint64_t *used);
/* Owner-only occupancy check. Posted returns remain occupied until collected.
 */
bool na_empty(const na_span *span, const uint64_t *used);
/* Trusted fixed-slot operation: initialized fixed span, capacity 1..4096. */
uint32_t na_take_fixed(na_span *span, uint64_t *used);
/* Owner-only, after take_fixed misses: a wide span moves its window to another
 * word with a free slot; true if one exists. Narrow spans return false. */
bool na_refill_fixed(na_span *span, uint64_t *used);
void na_give_fixed(na_span *span, uint64_t *used, uint32_t first);
uint32_t na_take(na_span *span, uint64_t *used, uint32_t count,
                 uint32_t alignment, uint32_t origin);
void na_give(na_span *span, uint64_t *used, uint32_t first);
void na_post(const na_span *span, uint32_t first);
uint32_t na_collect(na_span *span, uint64_t *used);

/* Shared read-only search. Caller validates nonzero count/alignment, power-of-2
 * alignment, count <= capacity, and first <= capacity. Returns capacity on
 * miss. first need not be aligned; origin has the same meaning as in take.
 * The map is stable for the duration of this
 * call. */
uint32_t na_find(const uint64_t *used, uint32_t capacity, uint32_t count,
                 uint32_t alignment, uint32_t first, uint32_t origin);

/* Acquire a run within allowed bits. Returns 64 on miss or invalid geometry.
 * Release-clear the reserved bits after their last use. */
uint32_t na_reserve(_Atomic uint64_t *word, uint32_t count, uint32_t alignment,
                    uint64_t allowed);

#endif
