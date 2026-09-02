#include "nalloc/internal/page_container.h"

#include "nalloc/internal/bits.h"
#include "nalloc/internal/metadata_plane.h"

static nalloc_metadata_transaction_result
nalloc_page_container_result(nalloc_metadata_transaction_outcome outcome,
                             nalloc_vm_status status) {
  return (nalloc_metadata_transaction_result){outcome, status};
}

static nalloc_vm_status nalloc_page_container_prepare_page(void *context,
                                                           uintptr_t address,
                                                           size_t bytes) {
  (void)context;
  return address != 0U && bytes >= NALLOC_CHUNK_PAGE_BITMAP_BYTES
             ? NALLOC_VM_OK
             : NALLOC_VM_INVALID_ARGUMENT;
}

static nalloc_chunk_page_bitmap *
nalloc_page_container_bitmap(const nalloc_geometry_layout *layout,
                             nalloc_chunk_id chunk) {
  uintptr_t address = 0U;
  if (!nalloc_geometry_layout_try_chunk_record(layout, chunk, &address)) {
    return NULL;
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_chunk_page_bitmap *)address;
}

static bool nalloc_page_container_bounds(const nalloc_geometry_layout *layout,
                                         nalloc_page_id first,
                                         uint32_t page_count) {
  return layout != NULL && nalloc_page_id_is_valid(first) &&
         nalloc_geometry_page_in_chunk(first).value == 0U && page_count != 0U &&
         page_count <= NALLOC_PAGE_CONTAINER_PAGES &&
         first.value < layout->geometry.page_count &&
         page_count <= layout->geometry.page_count - first.value;
}

nalloc_metadata_transaction_result nalloc_page_container_prepare(
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_owner_token owner, nalloc_page_id first, uint32_t page_count) {
  if (!nalloc_page_container_bounds(layout, first, page_count) ||
      !nalloc_vm_backend_is_complete(backend) ||
      !nalloc_owner_token_is_valid(owner)) {
    return nalloc_page_container_result(NALLOC_METADATA_TRANSACTION_INVALID,
                                        NALLOC_VM_INVALID_ARGUMENT);
  }
  const uint8_t chunks =
      (uint8_t)((page_count + NALLOC_CHUNK_PAGES - 1U) / NALLOC_CHUNK_PAGES);
  for (uint8_t index = 0U; index < chunks; ++index) {
    const nalloc_chunk_id chunk = nalloc_chunk_id_make(
        nalloc_geometry_chunk_id(first).value + (uint32_t)index);
    uintptr_t address = 0U;
    if (!nalloc_geometry_layout_try_chunk_record(layout, chunk, &address)) {
      return nalloc_page_container_result(NALLOC_METADATA_TRANSACTION_INVALID,
                                          NALLOC_VM_INVALID_ARGUMENT);
    }
    const nalloc_metadata_transaction_result prepared =
        nalloc_metadata_page_ensure(layout, NALLOC_GEOMETRY_REGION_CHUNK,
                                    address, owner, backend,
                                    nalloc_page_container_prepare_page, NULL);
    if (prepared.outcome != NALLOC_METADATA_TRANSACTION_READY) {
      return prepared;
    }
    const uint32_t consumed = (uint32_t)index * NALLOC_CHUNK_PAGES;
    const uint32_t remaining = page_count - consumed;
    const uint16_t valid = remaining < NALLOC_CHUNK_PAGES
                               ? (uint16_t)remaining
                               : (uint16_t)NALLOC_CHUNK_PAGES;
    nalloc_chunk_page_bitmap *const bitmap =
        nalloc_page_container_bitmap(layout, chunk);
    if (bitmap == NULL ||
        !nalloc_chunk_page_bitmap_initialize(bitmap, valid, true)) {
      return nalloc_page_container_result(
          NALLOC_METADATA_TRANSACTION_QUARANTINED, NALLOC_VM_OK);
    }
  }
  return nalloc_page_container_result(NALLOC_METADATA_TRANSACTION_READY,
                                      NALLOC_VM_OK);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static bool nalloc_page_container_run_candidate(
    const nalloc_geometry_layout *layout, nalloc_page_id container,
    uint32_t run_first, uint32_t run_count, uint32_t page_count,
    uint32_t alignment_pages, bool high, uint32_t *selected,
    uint32_t *selected_count) {
  if (run_count < page_count) {
    return false;
  }
  const uintptr_t page_bytes = (uintptr_t)layout->page_size;
  const uintptr_t alignment = (uintptr_t)alignment_pages * page_bytes;
  const uintptr_t begin = nalloc_geometry_page_address(
      &layout->geometry, nalloc_page_id_make(container.value + run_first));
  uintptr_t candidate = 0U;
  if (selected_count != NULL) {
    const uintptr_t end = begin + (uintptr_t)run_count * page_bytes;
    const uintptr_t last = end - (uintptr_t)page_count * page_bytes;
    const uintptr_t allocation = last & ~(alignment - (uintptr_t)1U);
    if (allocation < begin) {
      return false;
    }
    *selected = run_first;
    *selected_count =
        (uint32_t)((allocation - begin) / page_bytes) + page_count;
    return true;
  }
  if (high) {
    const uintptr_t last =
        begin + (uintptr_t)(run_count - page_count) * page_bytes;
    candidate = last & ~(alignment - (uintptr_t)1U);
    if (candidate < begin) {
      return false;
    }
  } else {
    candidate =
        (begin + alignment - (uintptr_t)1U) & ~(alignment - (uintptr_t)1U);
  }
  const uintptr_t delta = candidate - begin;
  if (delta / page_bytes > run_count - page_count) {
    return false;
  }
  *selected = run_first + (uint32_t)(delta / page_bytes);
  return true;
}

static bool nalloc_page_container_find(
    const nalloc_geometry_layout *layout, nalloc_page_id first,
    uint32_t container_pages, uint32_t page_count, uint32_t alignment_pages,
    bool high, uint32_t *selected, uint32_t *selected_count) {
  uint32_t run_first = 0U;
  uint32_t run_count = 0U;
  bool found = false;
  const uint8_t chunks =
      (uint8_t)((container_pages + NALLOC_CHUNK_PAGES - UINT32_C(1)) /
                NALLOC_CHUNK_PAGES);
  for (uint8_t chunk = 0U; chunk < chunks; ++chunk) {
    const nalloc_chunk_page_bitmap *const bitmap = nalloc_page_container_bitmap(
        layout, nalloc_chunk_id_make(nalloc_geometry_chunk_id(first).value +
                                     (uint32_t)chunk));
    if (bitmap == NULL) {
      return false;
    }
    for (uint8_t word = 0U; word < bitmap->word_count; ++word) {
      const uint32_t word_first =
          (uint32_t)chunk * NALLOC_CHUNK_PAGES + (uint32_t)word * UINT32_C(64);
      const uint32_t remaining = container_pages - word_first;
      const uint8_t span =
          remaining < UINT32_C(64) ? (uint8_t)remaining : UINT8_C(64);
      const uint64_t available =
          bitmap->free_words[word] & nalloc_u64_low_bits(span);
      uint8_t bit = 0U;
      while (bit < span) {
        const uint64_t shifted = available >> bit;
        if ((shifted & UINT64_C(1)) == 0U) {
          uint32_t candidate = 0U;
          if (run_count != 0U &&
              nalloc_page_container_run_candidate(
                  layout, first, run_first, run_count, page_count,
                  alignment_pages, high, &candidate, selected_count)) {
            *selected = candidate;
            found = true;
            if (!high) {
              return true;
            }
          }
          run_count = 0U;
          if (shifted == 0U) {
            break;
          }
          bit = (uint8_t)(bit + nalloc_u64_trailing_zeroes(shifted));
          continue;
        }
        const unsigned int available_count =
            shifted == UINT64_MAX ? 64U : nalloc_u64_trailing_zeroes(~shifted);
        const uint8_t run = available_count > (unsigned int)(span - bit)
                                ? (uint8_t)(span - bit)
                                : (uint8_t)available_count;
        if (run_count == 0U) {
          run_first = word_first + bit;
        }
        run_count += run;
        bit = (uint8_t)(bit + run);
      }
    }
  }
  uint32_t candidate = 0U;
  if (nalloc_page_container_run_candidate(layout, first, run_first, run_count,
                                          page_count, alignment_pages, high,
                                          &candidate, selected_count)) {
    *selected = candidate;
    found = true;
  }
  return found;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static bool nalloc_page_container_apply(const nalloc_geometry_layout *layout,
                                        nalloc_page_range range, bool release) {
  if (release) {
    uint32_t checked = 0U;
    while (checked < range.page_count) {
      const nalloc_page_id page =
          nalloc_page_id_make(range.first.value + checked);
      nalloc_chunk_page_bitmap *const bitmap =
          nalloc_page_container_bitmap(layout, nalloc_geometry_chunk_id(page));
      const nalloc_chunk_page_id local = nalloc_geometry_page_in_chunk(page);
      const uint16_t count = (uint16_t)((range.page_count - checked <
                                         NALLOC_CHUNK_PAGES - local.value)
                                            ? range.page_count - checked
                                            : NALLOC_CHUNK_PAGES - local.value);
      if (!nalloc_chunk_page_bitmap_range_is_allocated(bitmap, local, count)) {
        return false;
      }
      checked += count;
    }
  }
  uint32_t consumed = 0U;
  while (consumed < range.page_count) {
    const nalloc_page_id page =
        nalloc_page_id_make(range.first.value + consumed);
    nalloc_chunk_page_bitmap *const bitmap =
        nalloc_page_container_bitmap(layout, nalloc_geometry_chunk_id(page));
    const nalloc_chunk_page_id local = nalloc_geometry_page_in_chunk(page);
    const uint16_t count = (uint16_t)((range.page_count - consumed <
                                       NALLOC_CHUNK_PAGES - local.value)
                                          ? range.page_count - consumed
                                          : NALLOC_CHUNK_PAGES - local.value);
    const bool changed =
        release
            ? nalloc_chunk_page_bitmap_try_release_range(bitmap, local, count)
            : nalloc_chunk_page_bitmap_try_claim_range(bitmap, local, count);
    if (!changed) {
      if (!release) {
        const nalloc_page_range rollback = {range.first, consumed};
        (void)nalloc_page_container_apply(layout, rollback, true);
      }
      return false;
    }
    consumed += count;
  }
  return true;
}

bool nalloc_page_container_reserve(const nalloc_geometry_layout *layout,
                                   nalloc_page_id first,
                                   uint32_t container_pages,
                                   uint32_t page_count,
                                   uint32_t alignment_pages, bool high,
                                   nalloc_page_range *range) {
  uint32_t offset = 0U;
  if (range == NULL ||
      !nalloc_page_container_bounds(layout, first, container_pages) ||
      page_count == 0U || page_count > container_pages ||
      alignment_pages > container_pages ||
      !nalloc_size_is_power_of_two((size_t)alignment_pages) ||
      !nalloc_page_container_find(layout, first, container_pages, page_count,
                                  alignment_pages, high, &offset, NULL)) {
    return false;
  }
  const nalloc_page_range reserved = {nalloc_page_id_make(first.value + offset),
                                      page_count};
  if (!nalloc_page_container_apply(layout, reserved, false)) {
    return false;
  }
  *range = reserved;
  return true;
}

bool nalloc_page_container_reserve_tail(const nalloc_geometry_layout *layout,
                                        nalloc_page_id first,
                                        uint32_t container_pages,
                                        uint32_t minimum_pages,
                                        uint32_t alignment_pages,
                                        nalloc_page_range *range) {
  uint32_t offset = 0U;
  uint32_t page_count = 0U;
  if (range == NULL ||
      !nalloc_page_container_bounds(layout, first, container_pages) ||
      minimum_pages == 0U || minimum_pages > container_pages ||
      alignment_pages > container_pages ||
      !nalloc_size_is_power_of_two((size_t)alignment_pages) ||
      !nalloc_page_container_find(layout, first, container_pages, minimum_pages,
                                  alignment_pages, true, &offset,
                                  &page_count)) {
    return false;
  }
  const nalloc_page_range reserved = {nalloc_page_id_make(first.value + offset),
                                      page_count};
  if (!nalloc_page_container_apply(layout, reserved, false)) {
    return false;
  }
  *range = reserved;
  return true;
}

bool nalloc_page_container_return(const nalloc_geometry_layout *layout,
                                  nalloc_page_id first,
                                  uint32_t container_pages,
                                  nalloc_page_range range) {
  return nalloc_page_container_bounds(layout, first, container_pages) &&
         nalloc_page_id_is_valid(range.first) && range.page_count != 0U &&
         range.first.value >= first.value &&
         range.first.value - first.value <= container_pages &&
         range.page_count <=
             container_pages - (range.first.value - first.value) &&
         nalloc_page_container_apply(layout, range, true);
}

bool nalloc_page_container_is_canonical(const nalloc_geometry_layout *layout,
                                        nalloc_page_id first,
                                        uint32_t page_count) {
  if (!nalloc_page_container_bounds(layout, first, page_count)) {
    return false;
  }
  const uint8_t chunks =
      (uint8_t)((page_count + NALLOC_CHUNK_PAGES - 1U) / NALLOC_CHUNK_PAGES);
  for (uint8_t index = 0U; index < chunks; ++index) {
    const nalloc_chunk_page_bitmap *const bitmap = nalloc_page_container_bitmap(
        layout, nalloc_chunk_id_make(nalloc_geometry_chunk_id(first).value +
                                     (uint32_t)index));
    if (!nalloc_chunk_page_bitmap_is_canonical(bitmap)) {
      return false;
    }
  }
  return true;
}

bool nalloc_page_container_is_empty(const nalloc_geometry_layout *layout,
                                    nalloc_page_id first, uint32_t page_count) {
  if (!nalloc_page_container_is_canonical(layout, first, page_count)) {
    return false;
  }
  const uint8_t chunks =
      (uint8_t)((page_count + NALLOC_CHUNK_PAGES - 1U) / NALLOC_CHUNK_PAGES);
  for (uint8_t index = 0U; index < chunks; ++index) {
    const nalloc_chunk_page_bitmap *const bitmap = nalloc_page_container_bitmap(
        layout, nalloc_chunk_id_make(nalloc_geometry_chunk_id(first).value +
                                     (uint32_t)index));
    if (nalloc_chunk_page_bitmap_available(bitmap) !=
        bitmap->valid_page_count) {
      return false;
    }
  }
  return true;
}
