#ifndef NALLOC_RANGE_H
#define NALLOC_RANGE_H

#include <stdatomic.h>
#include <stdint.h>

/* Internal experiment API: arrays cover capacity units and start at zero.
 * The owner alone calls take/give/collect. Remote threads only call post.
 * Geometry and array addresses stay fixed until every allocation is returned.
 * length == NULL means fixed slots: take must request exactly one unit.
 * Otherwise only length[first] is written, never lengths of interior units.
 * A successful take returns a unit index; failure returns capacity.
 * Give/post require a live allocation start, exactly once per allocation.
 * hint starts at zero. Every word before it is full; only the owner changes it.
 * Reset hint when replacing the maps or rebuilding the span geometry.
 * The caller initializes the atomic words and verifies they are lock-free.
 * origin is the base address in units, modulo alignment. Aligned search
 * chooses first such that (origin + first) % alignment == 0.
 */
typedef struct {
  uint64_t *used;
  _Atomic uint64_t *returned;
  uint32_t *length;
  uint32_t capacity;
  uint32_t hint;
} na_span;

uint32_t na_take(na_span *span, uint32_t count, uint32_t alignment,
                 uint32_t origin);
void na_give(na_span *span, uint32_t first);
void na_post(const na_span *span, uint32_t first);
uint32_t na_collect(na_span *span);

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
