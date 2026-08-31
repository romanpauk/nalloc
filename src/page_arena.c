#include "nalloc/internal/page_arena.h"

#include "nalloc/internal/bits.h"
#include "nalloc/internal/descriptor_span.h"
#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/page_bitmap.h"

static nalloc_page_arena_result
nalloc_page_arena_make_result(nalloc_page_arena_outcome outcome,
                              nalloc_vm_status operation_status) {
  const nalloc_page_arena_result result = {outcome, operation_status};
  return result;
}

static nalloc_page_arena_result
nalloc_page_arena_metadata_result(nalloc_metadata_transaction_result result);

static bool
nalloc_page_arena_context_is_valid(const nalloc_page_arena *arena,
                                   const nalloc_geometry_layout *layout) {
  return arena != NULL && layout != NULL &&
         nalloc_owner_token_is_valid(arena->owner) &&
         arena->chunk_count <= NALLOC_PAGE_ARENA_CHUNK_CAPACITY &&
         (arena->chunk_count == 0U || arena->cursor < arena->chunk_count) &&
         (arena->described_chunk_mask &
          (uint8_t)~nalloc_u64_low_bits(arena->chunk_count)) == 0U &&
         (arena->isolated_chunk_mask &
          (uint8_t)~nalloc_u64_low_bits(arena->chunk_count)) == 0U &&
         layout->geometry.chunk_count != 0U &&
         layout->geometry.page_count != 0U && layout->page_size != 0U;
}

static nalloc_chunk_page_bitmap *
nalloc_page_arena_bitmap(const nalloc_geometry_layout *layout,
                         nalloc_chunk_id chunk) {
  uintptr_t address = 0U;
  if (!nalloc_geometry_layout_try_chunk_record(layout, chunk, &address)) {
    return NULL;
  }
  /* The chunk lifecycle establishes accessibility before owned lookup. */
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_chunk_page_bitmap *)address;
}

static nalloc_chunk_lifecycle_record *
nalloc_page_arena_lifecycle(const nalloc_geometry_layout *layout,
                            nalloc_chunk_id chunk, uintptr_t *address) {
  if (!nalloc_geometry_layout_try_lifecycle_record(layout, chunk, address)) {
    return NULL;
  }
  /* The metadata transaction establishes accessibility before dereference. */
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_chunk_lifecycle_record *)*address;
}

bool nalloc_page_arena_initialize(nalloc_page_arena *arena,
                                  nalloc_owner_token owner) {
  if (arena == NULL || !nalloc_owner_token_is_valid(owner)) {
    return false;
  }
  *arena = (nalloc_page_arena){0};
  arena->owner = owner;
  for (uint8_t index = 0U; index < NALLOC_PAGE_ARENA_CHUNK_CAPACITY; ++index) {
    arena->entries[index].chunk = nalloc_chunk_id_invalid();
  }
  return true;
}

bool nalloc_page_arena_allocate_range(nalloc_page_arena *arena,
                                      const nalloc_geometry_layout *layout,
                                      uint8_t start_entry, uint16_t page_count,
                                      nalloc_page_id *first_page) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) ||
      first_page == NULL || arena->chunk_count == 0U ||
      start_entry >= arena->chunk_count || page_count == 0U ||
      page_count > NALLOC_CHUNK_PAGES) {
    return false;
  }
  for (uint8_t offset = 0U; offset < arena->chunk_count; ++offset) {
    const uint8_t entry =
        (uint8_t)(((uint16_t)start_entry + offset) % arena->chunk_count);
    if ((arena->isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) != 0U) {
      continue;
    }
    nalloc_chunk_page_bitmap *const bitmap =
        nalloc_page_arena_bitmap(layout, arena->entries[entry].chunk);
    nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
    if (bitmap != NULL &&
        nalloc_chunk_page_bitmap_can_allocate(bitmap, page_count) &&
        nalloc_chunk_page_bitmap_allocate_range(bitmap, page_count, &local)) {
      const uint32_t chunk_first = arena->entries[entry].chunk.value
                                   << NALLOC_CHUNK_PAGE_SHIFT;
      if (chunk_first > UINT32_MAX - local.value) {
        (void)nalloc_chunk_page_bitmap_try_release_range(bitmap, local,
                                                         page_count);
        return false;
      }
      const nalloc_page_id result =
          nalloc_page_id_make(chunk_first + local.value);
      if (result.value >= layout->geometry.page_count) {
        (void)nalloc_chunk_page_bitmap_try_release_range(bitmap, local,
                                                         page_count);
        return false;
      }
      *first_page = result;
      arena->cursor = (uint8_t)((entry + UINT8_C(1)) % arena->chunk_count);
      return true;
    }
  }
  return false;
}

static bool
nalloc_page_arena_entry_is_empty(const nalloc_page_arena *arena,
                                 const nalloc_geometry_layout *layout,
                                 uint8_t entry_index) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) ||
      entry_index >= arena->chunk_count) {
    return false;
  }
  nalloc_chunk_page_bitmap *const bitmap =
      nalloc_page_arena_bitmap(layout, arena->entries[entry_index].chunk);
  return bitmap != NULL &&
         nalloc_chunk_page_bitmap_available(bitmap) ==
             bitmap->valid_page_count &&
         ((arena->described_chunk_mask &
           (uint8_t)(UINT8_C(1) << entry_index)) == 0U ||
          nalloc_descriptor_chunk_is_inactive(
              layout, arena->entries[entry_index].chunk));
}

bool nalloc_page_arena_isolate_empty_chunk(nalloc_page_arena *arena,
                                           const nalloc_geometry_layout *layout,
                                           uint8_t entry_index) {
  if (!nalloc_page_arena_entry_is_empty(arena, layout, entry_index)) {
    return false;
  }
  const uint8_t bit = (uint8_t)(UINT8_C(1) << entry_index);
  if ((arena->isolated_chunk_mask & bit) != 0U) {
    return false;
  }
  arena->isolated_chunk_mask |= bit;
  return true;
}

bool nalloc_page_arena_restore_isolated_chunk(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    uint8_t entry_index) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) ||
      entry_index >= arena->chunk_count) {
    return false;
  }
  const uint8_t bit = (uint8_t)(UINT8_C(1) << entry_index);
  if ((arena->isolated_chunk_mask & bit) == 0U ||
      !nalloc_page_arena_entry_is_empty(arena, layout, entry_index)) {
    return false;
  }
  arena->isolated_chunk_mask &= (uint8_t)~bit;
  return true;
}

bool nalloc_page_arena_release_terminal_isolation(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    uint8_t entry_index) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) ||
      entry_index >= arena->chunk_count) {
    return false;
  }
  const uint8_t bit = (uint8_t)(UINT8_C(1) << entry_index);
  nalloc_chunk_page_bitmap *const bitmap =
      nalloc_page_arena_bitmap(layout, arena->entries[entry_index].chunk);
  if ((arena->isolated_chunk_mask & bit) == 0U || bitmap == NULL ||
      nalloc_chunk_page_bitmap_available(bitmap) != 0U) {
    return false;
  }
  arena->isolated_chunk_mask &= (uint8_t)~bit;
  return true;
}

bool nalloc_page_arena_try_isolated_entry(const nalloc_page_arena *arena,
                                          nalloc_chunk_id chunk,
                                          uint8_t *entry_index) {
  if (arena == NULL || entry_index == NULL ||
      !nalloc_chunk_id_is_valid(chunk) ||
      arena->chunk_count > NALLOC_PAGE_ARENA_CHUNK_CAPACITY ||
      (arena->isolated_chunk_mask &
       (uint8_t)~nalloc_u64_low_bits(arena->chunk_count)) != 0U) {
    return false;
  }
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if (nalloc_chunk_id_equal(arena->entries[entry].chunk, chunk) &&
        (arena->isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) != 0U) {
      *entry_index = entry;
      return true;
    }
  }
  return false;
}

bool nalloc_page_arena_try_isolated_bitmap(nalloc_page_arena *arena,
                                           const nalloc_geometry_layout *layout,
                                           uint8_t entry_index,
                                           nalloc_chunk_page_bitmap **bitmap) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) || bitmap == NULL ||
      entry_index >= arena->chunk_count ||
      (arena->isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry_index)) ==
          0U) {
    return false;
  }
  nalloc_chunk_page_bitmap *const candidate =
      nalloc_page_arena_bitmap(layout, arena->entries[entry_index].chunk);
  if (candidate == NULL) {
    return false;
  }
  *bitmap = candidate;
  return true;
}

bool nalloc_page_arena_allocate_isolated_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    uint8_t start_entry, uint16_t minimum_pages, nalloc_page_id *first_page,
    uint16_t *page_count, uint8_t *entry_index) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) ||
      first_page == NULL || page_count == NULL || entry_index == NULL ||
      arena->chunk_count == 0U || start_entry >= arena->chunk_count ||
      minimum_pages == 0U || minimum_pages > NALLOC_CHUNK_PAGES) {
    return false;
  }
  for (uint8_t offset = 0U; offset < arena->chunk_count; ++offset) {
    const uint8_t entry =
        (uint8_t)(((uint16_t)start_entry + offset) % arena->chunk_count);
    if ((arena->isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    nalloc_chunk_page_bitmap *const bitmap =
        nalloc_page_arena_bitmap(layout, arena->entries[entry].chunk);
    if (bitmap == NULL || bitmap->free_longest < minimum_pages) {
      continue;
    }
    const uint16_t count = bitmap->free_longest;
    nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
    if (!nalloc_chunk_page_bitmap_allocate_range(bitmap, count, &local)) {
      return false;
    }
    const uint32_t chunk_first = arena->entries[entry].chunk.value
                                 << NALLOC_CHUNK_PAGE_SHIFT;
    if (chunk_first > UINT32_MAX - local.value) {
      (void)nalloc_chunk_page_bitmap_try_release_range(bitmap, local, count);
      return false;
    }
    *first_page = nalloc_page_id_make(chunk_first + local.value);
    *page_count = count;
    *entry_index = entry;
    arena->cursor = (uint8_t)((entry + UINT8_C(1)) % arena->chunk_count);
    return true;
  }
  return false;
}

bool nalloc_page_arena_try_release_range(nalloc_page_arena *arena,
                                         const nalloc_geometry_layout *layout,
                                         nalloc_page_id first_page,
                                         uint16_t page_count) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) ||
      !nalloc_page_id_is_valid(first_page) ||
      first_page.value >= layout->geometry.page_count || page_count == 0U ||
      page_count > NALLOC_CHUNK_PAGES) {
    return false;
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(first_page);
  const nalloc_chunk_page_id local = nalloc_geometry_page_in_chunk(first_page);
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if (nalloc_chunk_id_equal(arena->entries[entry].chunk, chunk)) {
      nalloc_chunk_page_bitmap *const bitmap =
          nalloc_page_arena_bitmap(layout, chunk);
      return bitmap != NULL && nalloc_chunk_page_bitmap_try_release_range(
                                   bitmap, local, page_count);
    }
  }
  return false;
}

static bool nalloc_page_arena_find_range(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count, uint8_t *entry_index,
    nalloc_chunk_page_id *local_page, nalloc_chunk_page_bitmap **bitmap) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) ||
      !nalloc_page_id_is_valid(first_page) || page_count == 0U ||
      page_count > NALLOC_CHUNK_PAGES || entry_index == NULL ||
      local_page == NULL || bitmap == NULL ||
      first_page.value >= layout->geometry.page_count ||
      page_count > layout->geometry.page_count - first_page.value) {
    return false;
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(first_page);
  *local_page = nalloc_geometry_page_in_chunk(first_page);
  if (page_count > (uint16_t)(NALLOC_CHUNK_PAGES - local_page->value)) {
    return false;
  }
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if (nalloc_chunk_id_equal(arena->entries[entry].chunk, chunk)) {
      *bitmap = nalloc_page_arena_bitmap(layout, chunk);
      if (*bitmap == NULL) {
        return false;
      }
      *entry_index = entry;
      return true;
    }
  }
  return false;
}

bool nalloc_page_arena_try_claim_range(nalloc_page_arena *arena,
                                       const nalloc_geometry_layout *layout,
                                       nalloc_page_id first_page,
                                       uint16_t page_count) {
  uint8_t entry = 0U;
  nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
  nalloc_chunk_page_bitmap *bitmap = NULL;
  return nalloc_page_arena_find_range(arena, layout, first_page, page_count,
                                      &entry, &local, &bitmap) &&
         nalloc_chunk_page_bitmap_try_claim_range(bitmap, local, page_count);
}

bool nalloc_page_arena_reserved_range_is_canonical(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count) {
  uint8_t entry = 0U;
  nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
  nalloc_chunk_page_bitmap *bitmap = NULL;
  return nalloc_page_arena_find_range(arena, layout, first_page, page_count,
                                      &entry, &local, &bitmap) &&
         nalloc_chunk_page_bitmap_range_is_allocated(bitmap, local, page_count);
}

nalloc_page_arena_result nalloc_page_arena_prepare_reserved_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, nalloc_page_id first_page,
    uint16_t page_count, nalloc_descriptor_span_free_state *state) {
  uint8_t entry = 0U;
  nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
  nalloc_chunk_page_bitmap *bitmap = NULL;
  if (state == NULL ||
      !nalloc_page_arena_find_range(arena, layout, first_page, page_count,
                                    &entry, &local, &bitmap) ||
      !nalloc_chunk_page_bitmap_range_is_allocated(bitmap, local, page_count)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }

  const nalloc_metadata_transaction_result metadata =
      nalloc_descriptor_span_prepare(layout, backend, arena->owner, first_page,
                                     page_count);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return nalloc_page_arena_metadata_result(metadata);
  }
  arena->described_chunk_mask |= (uint8_t)(UINT8_C(1) << entry);
  if (!nalloc_descriptor_span_try_free_state(layout, first_page, page_count,
                                             state)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         NALLOC_VM_OK);
  }
  return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_OK, NALLOC_VM_OK);
}

nalloc_page_arena_result nalloc_page_arena_retain_free_chunk(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, uint8_t entry_index,
    nalloc_page_id *first_page) {
  nalloc_page_id first = nalloc_page_id_invalid();
  uintptr_t payload = 0U;
  size_t bytes = 0U;
  if (!nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_vm_backend_is_complete(backend) || first_page == NULL ||
      entry_index >= arena->chunk_count ||
      (arena->isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry_index)) !=
          0U ||
      !nalloc_geometry_try_chunk_first_page(
          &layout->geometry, arena->entries[entry_index].chunk, &first)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_chunk_page_bitmap *const bitmap =
      nalloc_page_arena_bitmap(layout, arena->entries[entry_index].chunk);
  if (bitmap == NULL || !nalloc_chunk_page_bitmap_is_canonical(bitmap) ||
      bitmap->valid_page_count == 0U ||
      !nalloc_geometry_try_page_address(&layout->geometry, first, &payload) ||
      !nalloc_size_try_multiply((size_t)bitmap->valid_page_count,
                                layout->page_size, &bytes) ||
      bytes == 0U) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (nalloc_chunk_page_bitmap_available(bitmap) != bitmap->valid_page_count) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_UNAVAILABLE,
                                         NALLOC_VM_OK);
  }

  const nalloc_chunk_page_id local = nalloc_chunk_page_id_make(0U);
  if (!nalloc_chunk_page_bitmap_try_claim_range(bitmap, local,
                                                bitmap->valid_page_count)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_UNAVAILABLE,
                                         NALLOC_VM_OK);
  }

  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_FRESH;
  const nalloc_page_arena_result descriptors =
      nalloc_page_arena_prepare_reserved_range(
          arena, layout, backend, first, bitmap->valid_page_count, &state);
  if (descriptors.outcome != NALLOC_PAGE_ARENA_OK) {
    if (descriptors.outcome == NALLOC_PAGE_ARENA_SKIPPED ||
        descriptors.outcome == NALLOC_PAGE_ARENA_RETRYABLE) {
      if (!nalloc_chunk_page_bitmap_try_release_range(
              bitmap, local, bitmap->valid_page_count)) {
        return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                             descriptors.operation_status);
      }
    }
    return descriptors;
  }

  if (state != NALLOC_DESCRIPTOR_SPAN_RETAINED) {
    const nalloc_vm_status committed =
        nalloc_vm_commit(backend, payload, bytes);
    if (committed != NALLOC_VM_OK) {
      (void)nalloc_page_arena_quarantine_reserved_range(
          arena, layout, first, bitmap->valid_page_count);
      return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                           committed);
    }
    if (!nalloc_descriptor_span_try_mark_retained(layout, first,
                                                  bitmap->valid_page_count)) {
      (void)nalloc_page_arena_quarantine_reserved_range(
          arena, layout, first, bitmap->valid_page_count);
      return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                           NALLOC_VM_OK);
    }
  }

  if (!nalloc_chunk_page_bitmap_try_release_range(bitmap, local,
                                                  bitmap->valid_page_count)) {
    (void)nalloc_page_arena_quarantine_reserved_range(arena, layout, first,
                                                      bitmap->valid_page_count);
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         NALLOC_VM_OK);
  }
  *first_page = first;
  return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_OK, NALLOC_VM_OK);
}

nalloc_page_arena_result nalloc_page_arena_publish_slot_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count,
    nalloc_page_descriptor descriptor) {
  uint8_t entry = 0U;
  nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
  nalloc_chunk_page_bitmap *bitmap = NULL;
  if (!nalloc_descriptor_span_is_valid(layout, first_page, page_count,
                                       descriptor) ||
      !nalloc_page_arena_find_range(arena, layout, first_page, page_count,
                                    &entry, &local, &bitmap) ||
      (arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U ||
      (nalloc_page_descriptor_kind(descriptor) == NALLOC_PAGE_KIND_SLAB &&
       !nalloc_owner_token_equal(nalloc_page_descriptor_slab_owner(descriptor),
                                 arena->owner)) ||
      !nalloc_chunk_page_bitmap_range_is_allocated(bitmap, local, page_count)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (!nalloc_descriptor_span_try_publish(layout, first_page, page_count,
                                          descriptor)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         NALLOC_VM_OK);
  }
  return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_OK, NALLOC_VM_OK);
}

static nalloc_vm_status nalloc_page_arena_advise_huge_chunk(
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_chunk_id chunk, nalloc_chunk_page_bitmap *bitmap) {
  if (!nalloc_vm_backend_is_complete(backend) || bitmap == NULL ||
      !nalloc_chunk_page_bitmap_is_canonical(bitmap)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  const uint16_t available = nalloc_chunk_page_bitmap_available(bitmap);
  if ((layout->vm_capabilities & NALLOC_VM_CAP_HUGE_PAGE_ADVISE) == 0U ||
      (available != 0U && available != bitmap->valid_page_count)) {
    return NALLOC_VM_UNSUPPORTED;
  }
  if ((layout->vm_capabilities & NALLOC_VM_CAP_HUGE_PAGE_QUERY) == 0U ||
      !nalloc_size_is_power_of_two(layout->huge_page_size) ||
      layout->huge_page_size <= layout->page_size ||
      layout->huge_page_size % layout->page_size != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  if (bitmap->huge_page_advised != 0U) {
    return NALLOC_VM_OK;
  }
  nalloc_page_id first_page = nalloc_page_id_invalid();
  uintptr_t chunk_address = 0U;
  size_t chunk_bytes = 0U;
  nalloc_vm_region interior = {0};
  if (!nalloc_geometry_try_chunk_first_page(&layout->geometry, chunk,
                                            &first_page) ||
      !nalloc_geometry_try_page_address(&layout->geometry, first_page,
                                        &chunk_address) ||
      !nalloc_size_try_multiply((size_t)bitmap->valid_page_count,
                                layout->page_size, &chunk_bytes) ||
      !nalloc_vm_try_huge_page_range(chunk_address, chunk_bytes,
                                     layout->huge_page_size, &interior)) {
    return NALLOC_VM_UNSUPPORTED;
  }
  const nalloc_vm_status status = nalloc_vm_advise_huge(
      backend, interior.base, interior.bytes, NALLOC_VM_HUGE_PAGE_PREFER);
  if (status == NALLOC_VM_OK) {
    bitmap->huge_page_advised = 1U;
  }
  return status;
}

nalloc_vm_status nalloc_page_arena_advise_huge_if_full(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, nalloc_page_id page) {
  uint8_t entry = 0U;
  nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
  nalloc_chunk_page_bitmap *bitmap = NULL;
  if (!nalloc_vm_backend_is_complete(backend) ||
      !nalloc_page_arena_find_range(arena, layout, page, UINT16_C(1), &entry,
                                    &local, &bitmap) ||
      (arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  (void)local;
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id(page);
  nalloc_page_id first = nalloc_page_id_invalid();
  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_FRESH;
  const bool retained =
      nalloc_geometry_try_chunk_first_page(&layout->geometry, chunk, &first) &&
      nalloc_descriptor_span_try_free_state(layout, first,
                                            bitmap->valid_page_count, &state) &&
      state == NALLOC_DESCRIPTOR_SPAN_RETAINED;
  if (!retained && !nalloc_descriptor_chunk_is_fully_committed(layout, chunk)) {
    return NALLOC_VM_UNSUPPORTED;
  }
  return nalloc_page_arena_advise_huge_chunk(layout, backend, chunk, bitmap);
}

nalloc_vm_status nalloc_page_arena_advise_huge_isolated_committed(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, uint8_t entry_index) {
  nalloc_chunk_page_bitmap *bitmap = NULL;
  if (!nalloc_page_arena_try_isolated_bitmap(arena, layout, entry_index,
                                             &bitmap) ||
      bitmap->nonempty_word_mask != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  return nalloc_page_arena_advise_huge_chunk(
      layout, backend, arena->entries[entry_index].chunk, bitmap);
}

bool nalloc_page_arena_quarantine_reserved_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count) {
  uint8_t entry = 0U;
  nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
  nalloc_chunk_page_bitmap *bitmap = NULL;
  return nalloc_page_arena_find_range(arena, layout, first_page, page_count,
                                      &entry, &local, &bitmap) &&
         (arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) != 0U &&
         nalloc_chunk_page_bitmap_range_is_allocated(bitmap, local,
                                                     page_count) &&
         nalloc_descriptor_span_try_quarantine(layout, first_page, page_count);
}

bool nalloc_page_arena_try_release_described_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count) {
  uint8_t entry = 0U;
  nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
  nalloc_chunk_page_bitmap *bitmap = NULL;
  if (!nalloc_page_arena_find_range(arena, layout, first_page, page_count,
                                    &entry, &local, &bitmap) ||
      (arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U ||
      !nalloc_chunk_page_bitmap_range_is_allocated(bitmap, local, page_count)) {
    return false;
  }
  uintptr_t descriptor_address = 0U;
  if (!nalloc_geometry_try_descriptor(&layout->geometry, first_page,
                                      &descriptor_address)) {
    return false;
  }
  // The described-entry bit proves this descriptor page was observed READY.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor expected =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  if (!nalloc_descriptor_span_is_valid(layout, first_page, page_count,
                                       expected) ||
      (nalloc_page_descriptor_kind(expected) == NALLOC_PAGE_KIND_SLAB &&
       !nalloc_owner_token_equal(nalloc_page_descriptor_slab_owner(expected),
                                 arena->owner)) ||
      !nalloc_descriptor_span_try_retire(layout, first_page, page_count,
                                         expected)) {
    return false;
  }
  if (nalloc_chunk_page_bitmap_try_release_range(bitmap, local, page_count)) {
    return true;
  }
  (void)nalloc_descriptor_span_try_publish(layout, first_page, page_count,
                                           expected);
  return false;
}

nalloc_page_arena_result nalloc_page_arena_reclaim_retained_range(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend, nalloc_page_id first_page,
    uint16_t page_count) {
  uint8_t entry = 0U;
  nalloc_chunk_page_id local = nalloc_chunk_page_id_invalid();
  nalloc_chunk_page_bitmap *bitmap = NULL;
  uintptr_t payload = 0U;
  size_t bytes = 0U;
  if (!nalloc_vm_backend_is_complete(backend) ||
      !nalloc_page_arena_find_range(arena, layout, first_page, page_count,
                                    &entry, &local, &bitmap) ||
      (arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U ||
      !nalloc_geometry_try_page_address(&layout->geometry, first_page,
                                        &payload) ||
      !nalloc_size_try_multiply((size_t)page_count, layout->page_size,
                                &bytes)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if (!nalloc_chunk_page_bitmap_try_claim_range(bitmap, local, page_count)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_UNAVAILABLE,
                                         NALLOC_VM_OK);
  }

  nalloc_descriptor_span_free_state state = NALLOC_DESCRIPTOR_SPAN_FRESH;
  if (!nalloc_descriptor_span_try_free_state(layout, first_page, page_count,
                                             &state)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         NALLOC_VM_OK);
  }
  if (state != NALLOC_DESCRIPTOR_SPAN_RETAINED) {
    if (!nalloc_chunk_page_bitmap_try_release_range(bitmap, local,
                                                    page_count)) {
      return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                           NALLOC_VM_OK);
    }
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_UNAVAILABLE,
                                         NALLOC_VM_OK);
  }

  const nalloc_vm_status decommitted =
      nalloc_vm_decommit(backend, payload, bytes);
  bitmap->huge_page_advised = 0U;
  if (decommitted != NALLOC_VM_OK) {
    (void)nalloc_descriptor_span_try_abort_decommit(layout, first_page,
                                                    page_count);
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         decommitted);
  }
  if (!nalloc_descriptor_span_try_finish_decommit(layout, first_page,
                                                  page_count)) {
    (void)nalloc_descriptor_span_try_abort_decommit(layout, first_page,
                                                    page_count);
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         NALLOC_VM_OK);
  }
  if (!nalloc_chunk_page_bitmap_try_release_range(bitmap, local, page_count)) {
    (void)nalloc_descriptor_span_try_quarantine(layout, first_page, page_count);
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         NALLOC_VM_OK);
  }
  return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_OK, NALLOC_VM_OK);
}

// Callback signatures are fixed by nalloc_metadata_initializer_fn.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static nalloc_vm_status
nalloc_page_arena_initialize_lifecycle_page(void *context, uintptr_t address,
                                            size_t bytes) {
  (void)context;
  if (bytes == 0U || bytes % NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  nalloc_chunk_lifecycle_record *const records =
      (nalloc_chunk_lifecycle_record *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_chunk_lifecycle_array_initialize(
             records, bytes / NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES)
             ? NALLOC_VM_OK
             : NALLOC_VM_UNSUPPORTED;
}

static nalloc_vm_status nalloc_page_arena_prepare_chunk_page(void *context,
                                                             uintptr_t address,
                                                             size_t bytes) {
  (void)context;
  return address != 0U && bytes >= NALLOC_CHUNK_PAGE_BITMAP_BYTES
             ? NALLOC_VM_OK
             : NALLOC_VM_INVALID_ARGUMENT;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

_Static_assert(NALLOC_METADATA_TRANSACTION_SKIPPED + UINT8_C(2) ==
                       NALLOC_PAGE_ARENA_SKIPPED &&
                   NALLOC_METADATA_TRANSACTION_RETRYABLE + UINT8_C(2) ==
                       NALLOC_PAGE_ARENA_RETRYABLE &&
                   NALLOC_METADATA_TRANSACTION_QUARANTINED + UINT8_C(2) ==
                       NALLOC_PAGE_ARENA_QUARANTINED &&
                   NALLOC_METADATA_TRANSACTION_INVALID + UINT8_C(2) ==
                       NALLOC_PAGE_ARENA_INVALID,
               "metadata failures have a fixed arena outcome offset");

static nalloc_page_arena_result
nalloc_page_arena_metadata_result(nalloc_metadata_transaction_result result) {
  const nalloc_page_arena_outcome outcome =
      result.outcome == NALLOC_METADATA_TRANSACTION_READY
          ? NALLOC_PAGE_ARENA_INVALID
          : (nalloc_page_arena_outcome)(result.outcome + UINT8_C(2));
  return (nalloc_page_arena_result){outcome, result.operation_status};
}

static nalloc_page_arena_result nalloc_page_arena_abort_acquire(
    nalloc_chunk_claim_directory *directory, nalloc_chunk_claim_group *groups,
    uint32_t group_count, nalloc_chunk_lifecycle_record *lifecycle,
    nalloc_chunk_owner_stamp stamp, nalloc_chunk_id chunk,
    nalloc_metadata_transaction_result failure) {
  if (failure.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
      failure.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE) {
    if (nalloc_chunk_lifecycle_abort_initialization(lifecycle, stamp) !=
            NALLOC_CHUNK_LIFECYCLE_OK ||
        !nalloc_chunk_claim_directory_try_release(directory, groups,
                                                  group_count, chunk)) {
      return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                           failure.operation_status);
    }
  } else {
    (void)nalloc_chunk_lifecycle_quarantine(
        lifecycle, stamp, NALLOC_CHUNK_LIFECYCLE_INITIALIZING);
  }
  return nalloc_page_arena_metadata_result(failure);
}

nalloc_page_arena_result nalloc_page_arena_acquire_chunk(
    nalloc_page_arena *arena, nalloc_chunk_claim_directory *directory,
    nalloc_chunk_claim_group *groups, uint32_t group_count,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    uint32_t start_group, uint16_t start_local, uint32_t attempt_budget,
    nalloc_chunk_id *acquired_chunk) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) || directory == NULL ||
      groups == NULL || !nalloc_vm_backend_is_complete(backend) ||
      acquired_chunk == NULL ||
      arena->chunk_count == NALLOC_PAGE_ARENA_CHUNK_CAPACITY) {
    return nalloc_page_arena_make_result(
        arena != NULL && arena->chunk_count == NALLOC_PAGE_ARENA_CHUNK_CAPACITY
            ? NALLOC_PAGE_ARENA_NO_CAPACITY
            : NALLOC_PAGE_ARENA_INVALID,
        NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  uint32_t claimed_group = 0U;
  const nalloc_chunk_claim_directory_result claim =
      nalloc_chunk_claim_directory_try_claim(
          directory, groups, group_count, start_group, start_local,
          attempt_budget, &chunk, &claimed_group);
  (void)claimed_group;
  if (claim != NALLOC_CHUNK_CLAIM_DIRECTORY_CLAIMED) {
    return nalloc_page_arena_make_result(
        claim == NALLOC_CHUNK_CLAIM_DIRECTORY_UNAVAILABLE
            ? NALLOC_PAGE_ARENA_UNAVAILABLE
            : NALLOC_PAGE_ARENA_INVALID,
        claim == NALLOC_CHUNK_CLAIM_DIRECTORY_UNAVAILABLE
            ? NALLOC_VM_OK
            : NALLOC_VM_INVALID_ARGUMENT);
  }

  uintptr_t lifecycle_address = 0U;
  uintptr_t bitmap_address = 0U;
  nalloc_chunk_lifecycle_record *const lifecycle =
      nalloc_page_arena_lifecycle(layout, chunk, &lifecycle_address);
  if (lifecycle == NULL || !nalloc_geometry_layout_try_chunk_record(
                               layout, chunk, &bitmap_address)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  nalloc_metadata_transaction_result metadata = nalloc_metadata_page_ensure(
      layout, NALLOC_GEOMETRY_REGION_LIFECYCLE, lifecycle_address, arena->owner,
      backend, nalloc_page_arena_initialize_lifecycle_page, NULL);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    if (metadata.outcome == NALLOC_METADATA_TRANSACTION_SKIPPED ||
        metadata.outcome == NALLOC_METADATA_TRANSACTION_RETRYABLE) {
      if (!nalloc_chunk_claim_directory_try_release(directory, groups,
                                                    group_count, chunk)) {
        return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                             metadata.operation_status);
      }
    }
    return nalloc_page_arena_metadata_result(metadata);
  }

  nalloc_chunk_owner_stamp stamp = {0};
  const nalloc_chunk_lifecycle_result begun =
      nalloc_chunk_lifecycle_begin_claimed(lifecycle, arena->owner, &stamp);
  if (begun != NALLOC_CHUNK_LIFECYCLE_OK) {
    return nalloc_page_arena_make_result(
        begun == NALLOC_CHUNK_LIFECYCLE_GENERATION_EXHAUSTED
            ? NALLOC_PAGE_ARENA_QUARANTINED
            : NALLOC_PAGE_ARENA_INVALID,
        NALLOC_VM_OK);
  }

  metadata = nalloc_metadata_page_ensure(
      layout, NALLOC_GEOMETRY_REGION_CHUNK, bitmap_address, arena->owner,
      backend, nalloc_page_arena_prepare_chunk_page, NULL);
  if (metadata.outcome != NALLOC_METADATA_TRANSACTION_READY) {
    return nalloc_page_arena_abort_acquire(directory, groups, group_count,
                                           lifecycle, stamp, chunk, metadata);
  }

  nalloc_chunk_page_bitmap *const bitmap =
      nalloc_page_arena_bitmap(layout, chunk);
  const uint32_t first_page = chunk.value << NALLOC_CHUNK_PAGE_SHIFT;
  const uint32_t remaining = layout->geometry.page_count - first_page;
  const uint16_t valid_pages = remaining < NALLOC_CHUNK_PAGES
                                   ? (uint16_t)remaining
                                   : (uint16_t)NALLOC_CHUNK_PAGES;
  if (bitmap == NULL || valid_pages == 0U ||
      !nalloc_chunk_page_bitmap_initialize(bitmap, valid_pages, true) ||
      nalloc_chunk_lifecycle_publish_initialized(lifecycle, stamp) !=
          NALLOC_CHUNK_LIFECYCLE_OK) {
    (void)nalloc_chunk_lifecycle_quarantine(
        lifecycle, stamp, NALLOC_CHUNK_LIFECYCLE_INITIALIZING);
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         NALLOC_VM_OK);
  }

  arena->entries[arena->chunk_count] =
      (nalloc_page_arena_entry){chunk, stamp.generation};
  arena->described_chunk_mask &=
      (uint8_t)~(uint8_t)(UINT8_C(1) << arena->chunk_count);
  arena->isolated_chunk_mask &=
      (uint8_t)~(uint8_t)(UINT8_C(1) << arena->chunk_count);
  ++arena->chunk_count;
  if (arena->chunk_count == 1U) {
    arena->cursor = 0U;
  }
  *acquired_chunk = chunk;
  return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_OK, NALLOC_VM_OK);
}

static void nalloc_page_arena_remove_entry(nalloc_page_arena *arena,
                                           uint8_t entry_index) {
  const uint8_t last = (uint8_t)(arena->chunk_count - UINT8_C(1));
  if (entry_index != last) {
    arena->entries[entry_index] = arena->entries[last];
    const uint8_t last_bit =
        (uint8_t)(arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << last));
    arena->described_chunk_mask &=
        (uint8_t)~(uint8_t)(UINT8_C(1) << entry_index);
    if (last_bit != 0U) {
      arena->described_chunk_mask |= (uint8_t)(UINT8_C(1) << entry_index);
    }
    const uint8_t last_isolated =
        (uint8_t)(arena->isolated_chunk_mask & (uint8_t)(UINT8_C(1) << last));
    arena->isolated_chunk_mask &=
        (uint8_t)~(uint8_t)(UINT8_C(1) << entry_index);
    if (last_isolated != 0U) {
      arena->isolated_chunk_mask |= (uint8_t)(UINT8_C(1) << entry_index);
    }
  }
  arena->described_chunk_mask &= (uint8_t)~(uint8_t)(UINT8_C(1) << last);
  arena->isolated_chunk_mask &= (uint8_t)~(uint8_t)(UINT8_C(1) << last);
  arena->entries[last].chunk = nalloc_chunk_id_invalid();
  arena->entries[last].generation = 0U;
  --arena->chunk_count;
  if (arena->chunk_count == 0U) {
    arena->cursor = 0U;
  } else {
    arena->cursor = (uint8_t)(arena->cursor % arena->chunk_count);
  }
}

nalloc_page_arena_result nalloc_page_arena_retire_empty(
    nalloc_page_arena *arena, uint8_t entry_index,
    nalloc_chunk_claim_directory *directory, nalloc_chunk_claim_group *groups,
    uint32_t group_count, const nalloc_geometry_layout *layout) {
  if (!nalloc_page_arena_context_is_valid(arena, layout) || directory == NULL ||
      groups == NULL || entry_index >= arena->chunk_count) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_INVALID_ARGUMENT);
  }
  if ((arena->isolated_chunk_mask & (uint8_t)(UINT8_C(1) << entry_index)) !=
      0U) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_UNAVAILABLE,
                                         NALLOC_VM_OK);
  }
  const nalloc_page_arena_entry entry = arena->entries[entry_index];
  nalloc_chunk_page_bitmap *const bitmap =
      nalloc_page_arena_bitmap(layout, entry.chunk);
  if (bitmap == NULL ||
      nalloc_chunk_page_bitmap_available(bitmap) != bitmap->valid_page_count) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_UNAVAILABLE,
                                         NALLOC_VM_OK);
  }
  if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry_index)) !=
          0U &&
      !nalloc_descriptor_chunk_is_inactive(layout, entry.chunk)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_UNAVAILABLE,
                                         NALLOC_VM_OK);
  }
  uintptr_t lifecycle_address = 0U;
  nalloc_chunk_lifecycle_record *const lifecycle =
      nalloc_page_arena_lifecycle(layout, entry.chunk, &lifecycle_address);
  (void)lifecycle_address;
  const nalloc_chunk_owner_stamp stamp = {arena->owner, entry.generation};
  if (lifecycle == NULL || nalloc_chunk_lifecycle_begin_retire(
                               lifecycle, stamp) != NALLOC_CHUNK_LIFECYCLE_OK) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_OK);
  }
  nalloc_page_arena_remove_entry(arena, entry_index);
  if (nalloc_chunk_lifecycle_finish_retire(lifecycle, stamp) !=
      NALLOC_CHUNK_LIFECYCLE_OK) {
    (void)nalloc_chunk_lifecycle_quarantine(lifecycle, stamp,
                                            NALLOC_CHUNK_LIFECYCLE_RETIRING);
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_QUARANTINED,
                                         NALLOC_VM_OK);
  }
  if (!nalloc_chunk_claim_directory_try_release(directory, groups, group_count,
                                                entry.chunk)) {
    return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_INVALID,
                                         NALLOC_VM_OK);
  }
  return nalloc_page_arena_make_result(NALLOC_PAGE_ARENA_OK, NALLOC_VM_OK);
}

bool nalloc_page_arena_structure_is_canonical(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout) {
  if (!nalloc_page_arena_context_is_valid(arena, layout)) {
    return false;
  }
  for (size_t index = 0U; index < sizeof(arena->padding); ++index) {
    if (arena->padding[index] != 0U) {
      return false;
    }
  }
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if (!nalloc_chunk_id_is_valid(arena->entries[entry].chunk) ||
        arena->entries[entry].chunk.value >= layout->geometry.chunk_count ||
        arena->entries[entry].generation == 0U ||
        arena->entries[entry].generation >
            NALLOC_CHUNK_LIFECYCLE_GENERATION_MAX) {
      return false;
    }
    for (uint8_t prior = 0U; prior < entry; ++prior) {
      if (nalloc_chunk_id_equal(arena->entries[prior].chunk,
                                arena->entries[entry].chunk)) {
        return false;
      }
    }
  }
  for (uint8_t entry = arena->chunk_count;
       entry < NALLOC_PAGE_ARENA_CHUNK_CAPACITY; ++entry) {
    if (nalloc_chunk_id_is_valid(arena->entries[entry].chunk) ||
        arena->entries[entry].generation != 0U) {
      return false;
    }
  }
  return true;
}

bool nalloc_page_arena_is_canonical(const nalloc_page_arena *arena,
                                    const nalloc_geometry_layout *layout) {
  if (!nalloc_page_arena_structure_is_canonical(arena, layout)) {
    return false;
  }
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if (!nalloc_chunk_page_bitmap_is_canonical(
            nalloc_page_arena_bitmap(layout, arena->entries[entry].chunk))) {
      return false;
    }
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) != 0U &&
        !nalloc_descriptor_chunk_is_canonical(layout,
                                              arena->entries[entry].chunk)) {
      return false;
    }
    uintptr_t lifecycle_address = 0U;
    nalloc_chunk_lifecycle_record *const lifecycle =
        nalloc_page_arena_lifecycle(layout, arena->entries[entry].chunk,
                                    &lifecycle_address);
    (void)lifecycle_address;
    nalloc_chunk_lifecycle_snapshot snapshot = {0};
    if (lifecycle == NULL ||
        !nalloc_chunk_lifecycle_snapshot_read(lifecycle, &snapshot) ||
        snapshot.state != NALLOC_CHUNK_LIFECYCLE_OWNED ||
        !nalloc_owner_token_equal(snapshot.owner, arena->owner) ||
        snapshot.generation != arena->entries[entry].generation) {
      return false;
    }
  }
  return true;
}
