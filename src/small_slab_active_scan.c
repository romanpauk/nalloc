#include "nalloc/internal/small_slab_active.h"

/* Exact owner-arena scan retained as a diagnostic, test oracle, and benchmark.
 * Keeping it in a separate archive object prevents production preload users of
 * small-slab-active policy from linking this superseded selection mechanism. */

static nalloc_small_slab_active_candidates
nalloc_small_slab_active_no_candidates(void) {
  return (nalloc_small_slab_active_candidates){
      .dense = nalloc_page_id_invalid(),
      .empty = nalloc_page_id_invalid(),
      .sparse = nalloc_page_id_invalid(),
      .dense_available = UINT16_MAX,
      .sparse_available = UINT16_MAX,
      .dense_count = 0U,
      .empty_count = 0U,
      .sparse_count = 0U,
      .reserved = 0U,
  };
}

static void nalloc_small_slab_active_consider(
    nalloc_small_slab_active_candidates *candidates, nalloc_page_id anchor,
    uint16_t available, nalloc_small_slab_density_category category) {
  if (category == NALLOC_SMALL_SLAB_DENSITY_DENSE &&
      available < candidates->dense_available) {
    candidates->dense = anchor;
    candidates->dense_available = available;
  } else if (category == NALLOC_SMALL_SLAB_DENSITY_SPARSE &&
             available < candidates->sparse_available) {
    candidates->sparse = anchor;
    candidates->sparse_available = available;
  } else if (category == NALLOC_SMALL_SLAB_DENSITY_EMPTY &&
             !nalloc_page_id_is_valid(candidates->empty)) {
    candidates->empty = anchor;
  }
  if (category == NALLOC_SMALL_SLAB_DENSITY_DENSE) {
    ++candidates->dense_count;
  } else if (category == NALLOC_SMALL_SLAB_DENSITY_SPARSE) {
    ++candidates->sparse_count;
  } else if (category == NALLOC_SMALL_SLAB_DENSITY_EMPTY) {
    ++candidates->empty_count;
  }
}

bool nalloc_small_slab_active_candidates_scan(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id excluded,
    const nalloc_small_slab_density_policy *policy,
    nalloc_small_slab_active_candidates *candidates) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  if (candidates == NULL || size_record == NULL ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_small_slab_density_policy_is_canonical(
          policy, nalloc_size_class_slot_count(size_record))) {
    return false;
  }

  nalloc_small_slab_active_candidates candidate =
      nalloc_small_slab_active_no_candidates();
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t remaining = layout->geometry.page_count - first;
    const uint16_t page_count = remaining < NALLOC_CHUNK_PAGES
                                    ? (uint16_t)remaining
                                    : (uint16_t)NALLOC_CHUNK_PAGES;
    for (uint16_t local = 0U; local < page_count; ++local) {
      const nalloc_page_id page = nalloc_page_id_make(first + local);
      if (nalloc_page_id_equal(page, excluded)) {
        continue;
      }
      uint16_t available = 0U;
      const nalloc_small_slab_probe_outcome probed =
          nalloc_small_slab_try_local_probe(layout, arena->owner, size_class,
                                            page, &available);
      if (probed == NALLOC_SMALL_SLAB_PROBE_INVALID) {
        return false;
      }
      if (probed != NALLOC_SMALL_SLAB_PROBE_READY) {
        continue;
      }
      const nalloc_small_slab_density_category category =
          nalloc_small_slab_density_classify(
              policy, nalloc_size_class_slot_count(size_record), available);
      nalloc_small_slab_active_consider(&candidate, page, available, category);
    }
  }
  *candidates = candidate;
  return true;
}
