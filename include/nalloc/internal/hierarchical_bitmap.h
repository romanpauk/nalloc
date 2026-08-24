#ifndef NALLOC_INTERNAL_HIERARCHICAL_BITMAP_H
#define NALLOC_INTERNAL_HIERARCHICAL_BITMAP_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_HIERARCHICAL_BITMAP_CAPACITY UINT16_C(256)
#define NALLOC_HIERARCHICAL_BITMAP_WORDS UINT8_C(4)

typedef struct {
  uint64_t words[NALLOC_HIERARCHICAL_BITMAP_WORDS];
  uint16_t bit_count;
  uint8_t nonempty_word_mask;
  uint8_t padding[5];
} nalloc_hierarchical_bitmap;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_hierarchical_bitmap) == 40U);
#else
_Static_assert(sizeof(nalloc_hierarchical_bitmap) == 40U,
               "hierarchical bitmap layout must remain compact");
#endif

bool nalloc_hierarchical_bitmap_initialize(nalloc_hierarchical_bitmap *bitmap,
                                           uint16_t bit_count);
bool nalloc_hierarchical_bitmap_set(nalloc_hierarchical_bitmap *bitmap,
                                    uint16_t bit_index);
bool nalloc_hierarchical_bitmap_clear(nalloc_hierarchical_bitmap *bitmap,
                                      uint16_t bit_index);
bool nalloc_hierarchical_bitmap_find_at_or_after(
    const nalloc_hierarchical_bitmap *bitmap, uint16_t first_bit,
    uint16_t *bit_index);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_hierarchical_bitmap_is_canonical(
    const nalloc_hierarchical_bitmap *bitmap);

static inline bool
nalloc_hierarchical_bitmap_contains(const nalloc_hierarchical_bitmap *bitmap,
                                    uint16_t bit_index) {
  return bitmap != NULL && bit_index < bitmap->bit_count &&
         (bitmap->words[bit_index / UINT16_C(64)] &
          (UINT64_C(1) << (bit_index % UINT16_C(64)))) != 0U;
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif
