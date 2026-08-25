#include "nalloc/internal/retention_policy.h"

#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/page_bitmap.h"

typedef struct {
  nalloc_chunk_id chunk;
  uint16_t retained_pages;
  uint8_t fully_retained;
  uint8_t described;
} nalloc_retention_chunk;

_Static_assert(sizeof(nalloc_retention_chunk) == 8U,
               "cold retention scan caches compact chunk IDs, not pointers");

// Compact result construction intentionally takes the two distinct byte-sized
// status domains together.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_retention_result
nalloc_retention_result_make(nalloc_retention_outcome outcome,
                             nalloc_vm_status operation_status) {
  nalloc_retention_result result = {0};
  result.outcome = outcome;
  result.operation_status = operation_status;
  return result;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

bool nalloc_retention_policy_is_canonical(
    const nalloc_retention_policy *policy) {
  return policy != NULL &&
         policy->retained_page_limit <= NALLOC_RETENTION_OWNER_PAGE_CAPACITY &&
         policy->maximum_pages_per_pass != 0U &&
         policy->maximum_pages_per_pass <=
             NALLOC_RETENTION_OWNER_PAGE_CAPACITY &&
         policy->minimum_run_pages != 0U &&
         policy->minimum_run_pages <= NALLOC_CHUNK_PAGES &&
         policy->minimum_run_pages <= policy->maximum_pages_per_pass &&
         policy->maximum_runs_per_pass != 0U &&
         policy->maximum_runs_per_pass <= NALLOC_PAGE_ARENA_CHUNK_CAPACITY &&
         policy->reserved == 0U;
}

static bool nalloc_retention_chunk_records(
    const nalloc_geometry_layout *layout, nalloc_chunk_id chunk,
    nalloc_chunk_page_bitmap **bitmap,
    const nalloc_page_descriptor **descriptors, nalloc_page_id *first_page) {
  uintptr_t bitmap_address = 0U;
  uintptr_t descriptor_address = 0U;
  if (bitmap == NULL || descriptors == NULL || first_page == NULL ||
      !nalloc_geometry_layout_chunk_record_checked(layout, chunk,
                                                   &bitmap_address) ||
      !nalloc_geometry_chunk_first_page_checked(&layout->geometry, chunk,
                                                first_page) ||
      !nalloc_geometry_descriptor_checked(&layout->geometry, *first_page,
                                          &descriptor_address)) {
    return false;
  }
  // The canonical owned arena and described bit prove both records accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *bitmap = (nalloc_chunk_page_bitmap *)bitmap_address;
  *descriptors = (const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  return true;
}

static bool nalloc_retention_page_shape_is_valid(nalloc_page_kind kind,
                                                 bool available) {
  switch (kind) {
  case NALLOC_PAGE_KIND_UNUSED:
  case NALLOC_PAGE_KIND_RETAINED:
    return available;
  case NALLOC_PAGE_KIND_SLAB:
  case NALLOC_PAGE_KIND_PAGE_RUN:
  case NALLOC_PAGE_KIND_QUARANTINED:
    return !available;
  default:
    return false;
  }
}

static bool nalloc_retention_capture_chunks(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_retention_chunk chunks[NALLOC_PAGE_ARENA_CHUNK_CAPACITY],
    uint16_t *retained_pages) {
  if (retained_pages == NULL ||
      !nalloc_page_arena_is_canonical(arena, layout)) {
    return false;
  }
  uint16_t total = 0U;
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    nalloc_retention_chunk candidate = {
        .chunk = arena->entries[entry].chunk,
        .retained_pages = 0U,
        .fully_retained = 0U,
        .described = (uint8_t)((arena->described_chunk_mask >> entry) & 1U),
    };
    if (candidate.described != 0U) {
      nalloc_chunk_page_bitmap *bitmap = NULL;
      const nalloc_page_descriptor *descriptors = NULL;
      nalloc_page_id first_page = nalloc_page_id_invalid();
      if (!nalloc_retention_chunk_records(layout, candidate.chunk, &bitmap,
                                          &descriptors, &first_page)) {
        return false;
      }
      (void)first_page;
      for (uint16_t page = 0U; page < bitmap->valid_page_count; ++page) {
        const nalloc_page_kind kind =
            nalloc_page_descriptor_kind(descriptors[page]);
        const bool available =
            nalloc_chunk_page_bitmap_page_is_available_unchecked(bitmap, page);
        if (!nalloc_retention_page_shape_is_valid(kind, available)) {
          return false;
        }
        if (kind == NALLOC_PAGE_KIND_RETAINED) {
          ++candidate.retained_pages;
        }
      }
      candidate.fully_retained =
          candidate.retained_pages == bitmap->valid_page_count ? 1U : 0U;
      if (candidate.retained_pages >
          (uint16_t)(NALLOC_RETENTION_OWNER_PAGE_CAPACITY - total)) {
        return false;
      }
      total = (uint16_t)(total + candidate.retained_pages);
    }
    chunks[entry] = candidate;
  }
  *retained_pages = total;
  return true;
}

static nalloc_retention_result nalloc_retention_attempt(
    nalloc_retention_result result, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_page_id first_page, uint16_t page_count) {
  result.attempted_pages = (uint16_t)(result.attempted_pages + page_count);
  ++result.attempted_runs;
  const nalloc_page_arena_result reclaimed =
      nalloc_page_arena_reclaim_retained_run(arena, layout, backend, first_page,
                                             page_count);
  if (reclaimed.outcome == NALLOC_PAGE_ARENA_OK) {
    result.reclaimed_pages = (uint16_t)(result.reclaimed_pages + page_count);
    ++result.reclaimed_runs;
    result.outcome = NALLOC_RETENTION_OK;
    return result;
  }
  result.outcome = reclaimed.outcome == NALLOC_PAGE_ARENA_QUARANTINED
                       ? NALLOC_RETENTION_QUARANTINED
                       : NALLOC_RETENTION_INVALID;
  result.operation_status = reclaimed.operation_status;
  return result;
}

static bool nalloc_retention_can_attempt(const nalloc_retention_policy *policy,
                                         nalloc_retention_result result,
                                         uint16_t page_budget) {
  return result.attempted_runs < policy->maximum_runs_per_pass &&
         page_budget >= policy->minimum_run_pages;
}

static nalloc_retention_result nalloc_retention_reclaim_whole_chunks(
    const nalloc_retention_policy *policy, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    const nalloc_retention_chunk chunks[NALLOC_PAGE_ARENA_CHUNK_CAPACITY],
    uint16_t *page_budget, nalloc_retention_result result) {
  for (uint8_t entry = 0U;
       entry < arena->chunk_count &&
       nalloc_retention_can_attempt(policy, result, *page_budget);
       ++entry) {
    if (chunks[entry].fully_retained == 0U ||
        chunks[entry].retained_pages > *page_budget) {
      continue;
    }
    nalloc_page_id first_page = nalloc_page_id_invalid();
    if (!nalloc_geometry_chunk_first_page_checked(
            &layout->geometry, chunks[entry].chunk, &first_page)) {
      result.outcome = NALLOC_RETENTION_INVALID;
      return result;
    }
    result = nalloc_retention_attempt(result, arena, layout, backend,
                                      first_page, chunks[entry].retained_pages);
    if (result.outcome != NALLOC_RETENTION_OK) {
      return result;
    }
    *page_budget = (uint16_t)(*page_budget - chunks[entry].retained_pages);
  }
  return result;
}

static nalloc_retention_result nalloc_retention_reclaim_partial_chunks(
    const nalloc_retention_policy *policy, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    const nalloc_retention_chunk chunks[NALLOC_PAGE_ARENA_CHUNK_CAPACITY],
    uint16_t *page_budget, nalloc_retention_result result) {
  for (uint8_t entry = 0U;
       entry < arena->chunk_count &&
       nalloc_retention_can_attempt(policy, result, *page_budget);
       ++entry) {
    if (chunks[entry].described == 0U || chunks[entry].fully_retained != 0U) {
      continue;
    }
    nalloc_chunk_page_bitmap *bitmap = NULL;
    const nalloc_page_descriptor *descriptors = NULL;
    nalloc_page_id first_page = nalloc_page_id_invalid();
    if (!nalloc_retention_chunk_records(layout, chunks[entry].chunk, &bitmap,
                                        &descriptors, &first_page)) {
      result.outcome = NALLOC_RETENTION_INVALID;
      return result;
    }
    uint16_t page = 0U;
    while (page < bitmap->valid_page_count &&
           nalloc_retention_can_attempt(policy, result, *page_budget)) {
      if (nalloc_page_descriptor_kind(descriptors[page]) !=
          NALLOC_PAGE_KIND_RETAINED) {
        ++page;
        continue;
      }
      const uint16_t run_first = page;
      do {
        ++page;
      } while (page < bitmap->valid_page_count &&
               nalloc_page_descriptor_kind(descriptors[page]) ==
                   NALLOC_PAGE_KIND_RETAINED);
      const uint16_t run_pages = (uint16_t)(page - run_first);
      uint16_t selected = run_pages < *page_budget ? run_pages : *page_budget;
      if (selected < policy->minimum_run_pages) {
        continue;
      }
      const nalloc_page_id selected_page =
          nalloc_page_id_make(first_page.value + run_first);
      result = nalloc_retention_attempt(result, arena, layout, backend,
                                        selected_page, selected);
      if (result.outcome != NALLOC_RETENTION_OK) {
        return result;
      }
      *page_budget = (uint16_t)(*page_budget - selected);
    }
  }
  return result;
}

nalloc_retention_result nalloc_retention_reclaim_owner(
    const nalloc_retention_policy *policy, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend) {
  if (!nalloc_retention_policy_is_canonical(policy) ||
      !nalloc_vm_backend_is_complete(backend)) {
    return nalloc_retention_result_make(NALLOC_RETENTION_INVALID,
                                        NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_retention_chunk chunks[NALLOC_PAGE_ARENA_CHUNK_CAPACITY] = {0};
  uint16_t retained_pages = 0U;
  if (!nalloc_retention_capture_chunks(arena, layout, chunks,
                                       &retained_pages)) {
    return nalloc_retention_result_make(NALLOC_RETENTION_INVALID,
                                        NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_retention_result result =
      nalloc_retention_result_make(NALLOC_RETENTION_NO_WORK, NALLOC_VM_OK);
  result.retained_pages_observed = retained_pages;
  if (retained_pages <= policy->retained_page_limit) {
    return result;
  }
  const uint16_t excess =
      (uint16_t)(retained_pages - policy->retained_page_limit);
  uint16_t page_budget = excess < policy->maximum_pages_per_pass
                             ? excess
                             : policy->maximum_pages_per_pass;
  result.outcome = NALLOC_RETENTION_PARTIAL;
  result = nalloc_retention_reclaim_whole_chunks(policy, arena, layout, backend,
                                                 chunks, &page_budget, result);
  if (result.outcome == NALLOC_RETENTION_QUARANTINED ||
      result.outcome == NALLOC_RETENTION_INVALID) {
    return result;
  }
  result = nalloc_retention_reclaim_partial_chunks(
      policy, arena, layout, backend, chunks, &page_budget, result);
  if (result.outcome == NALLOC_RETENTION_QUARANTINED ||
      result.outcome == NALLOC_RETENTION_INVALID) {
    return result;
  }
  const uint16_t retained_after_success =
      (uint16_t)(retained_pages - result.reclaimed_pages);
  result.outcome = retained_after_success <= policy->retained_page_limit
                       ? NALLOC_RETENTION_OK
                       : NALLOC_RETENTION_PARTIAL;
  return result;
}
