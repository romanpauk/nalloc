#include "nalloc/internal/page_pool.h"

#include <string.h>

#include "nalloc/internal/bits.h"

#define NALLOC_CHUNK_DESCRIPTOR_BYTES                                          \
  ((size_t)(NALLOC_CHUNK_PAGES * NALLOC_DESCRIPTOR_BYTES))

typedef struct {
  uintptr_t chunk_record_page;
  uintptr_t descriptor_page;
  uint16_t local_chunk;
  uint16_t descriptor_unit;
  uint8_t chunk_record_unit;
} nalloc_page_pool_chunk_location;

typedef struct {
  bool chunk_record_page;
  bool descriptor_page;
} nalloc_page_pool_new_commits;

static uint16_t
nalloc_page_pool_descriptor_unit_count(const nalloc_page_pool_shard *shard,
                                       const nalloc_geometry_layout *layout) {
  const size_t bytes =
      (size_t)shard->directory.chunk_count * NALLOC_CHUNK_DESCRIPTOR_BYTES;
  return (uint16_t)((bytes + layout->page_size - 1U) / layout->page_size);
}

static uint8_t
nalloc_page_pool_chunk_record_unit_count(const nalloc_page_pool_shard *shard,
                                         const nalloc_geometry_layout *layout) {
  const size_t bytes =
      (size_t)shard->directory.chunk_count * NALLOC_GEOMETRY_CHUNK_RECORD_BYTES;
  return (uint8_t)((bytes + layout->page_size - 1U) / layout->page_size);
}

static bool
nalloc_page_pool_layout_is_supported(const nalloc_geometry_layout *layout) {
  unsigned int page_shift = 0U;
  return layout != NULL && layout->page_size >= NALLOC_MIN_PAGE_SIZE &&
         layout->page_size <= NALLOC_PAGE_POOL_MAX_PAGE_SIZE &&
         nalloc_page_shift_from_size(layout->page_size, &page_shift) &&
         page_shift == layout->geometry.page_shift &&
         layout->geometry.page_count != 0U &&
         layout->geometry.chunk_count != 0U &&
         layout->geometry.descriptor_base ==
             layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] &&
         layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] != 0U &&
         layout->bases[NALLOC_GEOMETRY_REGION_CHUNK] != 0U &&
         layout->bases[NALLOC_GEOMETRY_REGION_DESCRIPTOR] % layout->page_size ==
             0U &&
         layout->bases[NALLOC_GEOMETRY_REGION_CHUNK] % layout->page_size ==
             0U &&
         layout->geometry.descriptor_bytes <= SIZE_MAX &&
         layout->usable_bytes[NALLOC_GEOMETRY_REGION_DESCRIPTOR] >=
             (size_t)layout->geometry.descriptor_bytes;
}

static bool
nalloc_page_pool_shard_context_is_valid(const nalloc_page_pool_shard *shard,
                                        const nalloc_geometry_layout *layout) {
  if (shard == NULL || !nalloc_page_pool_layout_is_supported(layout) ||
      shard->directory.chunk_count == 0U ||
      shard->directory.chunk_count > NALLOC_CHUNK_DIRECTORY_CAPACITY ||
      shard->directory.first_chunk.value % NALLOC_CHUNK_DIRECTORY_CAPACITY !=
          0U ||
      shard->directory.first_chunk.value >= layout->geometry.chunk_count ||
      shard->directory.chunk_count >
          layout->geometry.chunk_count - shard->directory.first_chunk.value ||
      shard->committed_descriptor_pages.bit_count !=
          nalloc_page_pool_descriptor_unit_count(shard, layout)) {
    return false;
  }
  uintptr_t first_record = 0U;
  const nalloc_chunk_id last_chunk = nalloc_chunk_id_make(
      shard->directory.first_chunk.value + shard->directory.chunk_count - 1U);
  uintptr_t last_record = 0U;
  return nalloc_geometry_layout_chunk_record_checked(
             layout, shard->directory.first_chunk, &first_record) &&
         first_record % layout->page_size == 0U &&
         nalloc_geometry_layout_chunk_record_checked(layout, last_chunk,
                                                     &last_record);
}

bool nalloc_page_pool_shard_atomics_are_lock_free(
    const nalloc_page_pool_shard *shard) {
  return shard != NULL && atomic_is_lock_free(&shard->lock_state);
}

static void nalloc_page_pool_shard_lock(nalloc_page_pool_shard *shard) {
  uint32_t expected = 0U;
  while (!atomic_compare_exchange_weak_explicit(
      &shard->lock_state, &expected, UINT32_C(1), memory_order_acquire,
      memory_order_relaxed)) {
    expected = 0U;
    while (atomic_load_explicit(&shard->lock_state, memory_order_relaxed) !=
           0U) {
    }
  }
}

static void nalloc_page_pool_shard_unlock(nalloc_page_pool_shard *shard) {
  atomic_store_explicit(&shard->lock_state, 0U, memory_order_release);
}

bool nalloc_page_pool_shard_initialize(nalloc_page_pool_shard *shard,
                                       const nalloc_geometry_layout *layout,
                                       nalloc_chunk_id first_chunk,
                                       uint16_t chunk_count) {
  if (shard == NULL || !nalloc_page_pool_layout_is_supported(layout) ||
      !nalloc_chunk_id_is_valid(first_chunk) ||
      first_chunk.value % NALLOC_CHUNK_DIRECTORY_CAPACITY != 0U ||
      chunk_count == 0U || chunk_count > NALLOC_CHUNK_DIRECTORY_CAPACITY ||
      first_chunk.value >= layout->geometry.chunk_count ||
      chunk_count > layout->geometry.chunk_count - first_chunk.value) {
    return false;
  }
  memset(shard, 0, sizeof(*shard));
  atomic_init(&shard->lock_state, 0U);
  if (!nalloc_page_pool_shard_atomics_are_lock_free(shard) ||
      !nalloc_chunk_directory_initialize(&shard->directory, first_chunk,
                                         chunk_count)) {
    memset(shard, 0, sizeof(*shard));
    return false;
  }
  const uint16_t descriptor_units =
      nalloc_page_pool_descriptor_unit_count(shard, layout);
  if (descriptor_units == 0U ||
      descriptor_units > NALLOC_HIERARCHICAL_BITMAP_CAPACITY ||
      nalloc_page_pool_chunk_record_unit_count(shard, layout) == 0U ||
      nalloc_page_pool_chunk_record_unit_count(shard, layout) > UINT8_C(8) ||
      !nalloc_hierarchical_bitmap_initialize(&shard->committed_descriptor_pages,
                                             descriptor_units)) {
    memset(shard, 0, sizeof(*shard));
    return false;
  }
  return true;
}

static nalloc_chunk_page_bitmap *
nalloc_page_pool_records(const nalloc_page_pool_shard *shard,
                         const nalloc_geometry_layout *layout) {
  uintptr_t address = 0U;
  if (!nalloc_geometry_layout_chunk_record_checked(
          layout, shard->directory.first_chunk, &address)) {
    return NULL;
  }
  /* The commit protocol establishes accessibility before this conversion is
   * dereferenced. */
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return (nalloc_chunk_page_bitmap *)address;
}

static bool nalloc_page_pool_chunk_location_calculate(
    const nalloc_page_pool_shard *shard, const nalloc_geometry_layout *layout,
    nalloc_chunk_id chunk, nalloc_page_pool_chunk_location *location) {
  if (location == NULL || chunk.value < shard->directory.first_chunk.value) {
    return false;
  }
  const uint32_t local = chunk.value - shard->directory.first_chunk.value;
  if (local >= shard->directory.chunk_count) {
    return false;
  }
  uintptr_t records = 0U;
  nalloc_page_id first_page = nalloc_page_id_invalid();
  uintptr_t first_descriptor = 0U;
  if (!nalloc_geometry_layout_chunk_record_checked(
          layout, shard->directory.first_chunk, &records) ||
      !nalloc_geometry_chunk_first_page_checked(
          &layout->geometry, shard->directory.first_chunk, &first_page) ||
      !nalloc_geometry_descriptor_checked(&layout->geometry, first_page,
                                          &first_descriptor) ||
      records % layout->page_size != 0U ||
      first_descriptor % layout->page_size != 0U) {
    return false;
  }
  const size_t chunk_record_offset =
      (size_t)local * NALLOC_GEOMETRY_CHUNK_RECORD_BYTES;
  const size_t descriptor_offset =
      (size_t)local * NALLOC_CHUNK_DESCRIPTOR_BYTES;
  const size_t chunk_record_unit = chunk_record_offset / layout->page_size;
  const size_t descriptor_unit = descriptor_offset / layout->page_size;
  uintptr_t chunk_record_page = 0U;
  uintptr_t descriptor_page = 0U;
  if (chunk_record_unit >= UINT8_C(8) || descriptor_unit >= UINT16_MAX ||
      !nalloc_uintptr_add_checked(
          records, (uintptr_t)(chunk_record_unit * layout->page_size),
          &chunk_record_page) ||
      !nalloc_uintptr_add_checked(
          first_descriptor, (uintptr_t)(descriptor_unit * layout->page_size),
          &descriptor_page)) {
    return false;
  }
  *location = (nalloc_page_pool_chunk_location){
      chunk_record_page,
      descriptor_page,
      (uint16_t)local,
      (uint16_t)descriptor_unit,
      (uint8_t)chunk_record_unit,
  };
  return true;
}

static nalloc_vm_status
nalloc_page_pool_rollback_commits(nalloc_page_pool_shard *shard,
                                  const nalloc_vm_backend *backend,
                                  const nalloc_geometry_layout *layout,
                                  nalloc_page_pool_chunk_location location,
                                  nalloc_page_pool_new_commits commits) {
  nalloc_vm_status first_failure = NALLOC_VM_OK;
  if (commits.descriptor_page) {
    const nalloc_vm_status status = nalloc_vm_decommit(
        backend, location.descriptor_page, layout->page_size);
    if (status == NALLOC_VM_OK) {
      (void)nalloc_hierarchical_bitmap_clear(&shard->committed_descriptor_pages,
                                             location.descriptor_unit);
    } else {
      first_failure = status;
    }
  }
  if (commits.chunk_record_page) {
    const nalloc_vm_status status = nalloc_vm_decommit(
        backend, location.chunk_record_page, layout->page_size);
    if (status == NALLOC_VM_OK) {
      shard->committed_chunk_record_page_mask &=
          (uint8_t)~(UINT8_C(1) << location.chunk_record_unit);
    } else if (first_failure == NALLOC_VM_OK) {
      first_failure = status;
    }
  }
  return first_failure;
}

static nalloc_vm_status
nalloc_page_pool_commit_chunk_metadata(nalloc_page_pool_shard *shard,
                                       const nalloc_vm_backend *backend,
                                       const nalloc_geometry_layout *layout,
                                       nalloc_page_pool_chunk_location location,
                                       nalloc_page_pool_new_commits *commits) {
  *commits = (nalloc_page_pool_new_commits){0};
  const uint8_t record_bit =
      (uint8_t)(UINT8_C(1) << location.chunk_record_unit);
  if ((shard->committed_chunk_record_page_mask & record_bit) == 0U) {
    const nalloc_vm_status status = nalloc_vm_commit(
        backend, location.chunk_record_page, layout->page_size);
    if (status != NALLOC_VM_OK) {
      return status;
    }
    shard->committed_chunk_record_page_mask |= record_bit;
    commits->chunk_record_page = true;
  }
  if (!nalloc_hierarchical_bitmap_contains(&shard->committed_descriptor_pages,
                                           location.descriptor_unit)) {
    if (!nalloc_hierarchical_bitmap_set(&shard->committed_descriptor_pages,
                                        location.descriptor_unit)) {
      const nalloc_vm_status cleanup = nalloc_page_pool_rollback_commits(
          shard, backend, layout, location, *commits);
      return cleanup == NALLOC_VM_OK ? NALLOC_VM_SYSTEM_ERROR : cleanup;
    }
    const nalloc_vm_status status =
        nalloc_vm_commit(backend, location.descriptor_page, layout->page_size);
    if (status != NALLOC_VM_OK) {
      (void)nalloc_hierarchical_bitmap_clear(&shard->committed_descriptor_pages,
                                             location.descriptor_unit);
      const nalloc_vm_status cleanup = nalloc_page_pool_rollback_commits(
          shard, backend, layout, location, *commits);
      return cleanup == NALLOC_VM_OK ? status : cleanup;
    }
    commits->descriptor_page = true;
  }
  return NALLOC_VM_OK;
}

static uint16_t
nalloc_page_pool_chunk_valid_pages(const nalloc_geometry_layout *layout,
                                   nalloc_chunk_id chunk) {
  const uint32_t first = chunk.value << NALLOC_CHUNK_PAGE_SHIFT;
  const uint32_t remaining = layout->geometry.page_count - first;
  return remaining < NALLOC_CHUNK_PAGES ? (uint16_t)remaining
                                        : (uint16_t)NALLOC_CHUNK_PAGES;
}

static nalloc_vm_status nalloc_page_pool_open_chunk_locked(
    nalloc_page_pool_shard *shard, const nalloc_vm_backend *backend,
    const nalloc_geometry_layout *layout, nalloc_chunk_id chunk,
    nalloc_chunk_page_bitmap *records) {
  nalloc_page_pool_chunk_location location;
  if (!nalloc_page_pool_chunk_location_calculate(shard, layout, chunk,
                                                 &location)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  nalloc_page_pool_new_commits commits;
  const nalloc_vm_status commit_status = nalloc_page_pool_commit_chunk_metadata(
      shard, backend, layout, location, &commits);
  if (commit_status != NALLOC_VM_OK) {
    return commit_status;
  }
  nalloc_chunk_page_bitmap *const record = &records[location.local_chunk];
  const uint16_t valid_pages =
      nalloc_page_pool_chunk_valid_pages(layout, chunk);
  if (!nalloc_chunk_page_bitmap_initialize(record, valid_pages, true) ||
      !nalloc_chunk_directory_update(&shard->directory, records, chunk)) {
    memset(record, 0, sizeof(*record));
    const nalloc_vm_status cleanup = nalloc_page_pool_rollback_commits(
        shard, backend, layout, location, commits);
    return cleanup == NALLOC_VM_OK ? NALLOC_VM_SYSTEM_ERROR : cleanup;
  }
  return NALLOC_VM_OK;
}

static bool nalloc_page_pool_allocate_from_chunk_locked(
    nalloc_page_pool_shard *shard, const nalloc_geometry_layout *layout,
    nalloc_chunk_page_bitmap *records, nalloc_chunk_id chunk,
    uint16_t page_count, nalloc_page_id *first_page) {
  const uint16_t local =
      (uint16_t)(chunk.value - shard->directory.first_chunk.value);
  nalloc_chunk_page_bitmap previous = records[local];
  nalloc_chunk_page_id local_page = nalloc_chunk_page_id_invalid();
  if (!nalloc_chunk_page_bitmap_allocate_run(&records[local], page_count,
                                             &local_page) ||
      !nalloc_chunk_directory_update(&shard->directory, records, chunk)) {
    records[local] = previous;
    (void)nalloc_chunk_directory_update(&shard->directory, records, chunk);
    return false;
  }
  nalloc_page_id chunk_first = nalloc_page_id_invalid();
  if (!nalloc_geometry_chunk_first_page_checked(&layout->geometry, chunk,
                                                &chunk_first) ||
      !nalloc_geometry_page_id_in_same_chunk_checked(
          &layout->geometry, chunk_first, local_page, first_page)) {
    records[local] = previous;
    (void)nalloc_chunk_directory_update(&shard->directory, records, chunk);
    return false;
  }
  return true;
}

nalloc_vm_status nalloc_page_pool_shard_allocate_run(
    nalloc_page_pool_shard *shard, const nalloc_vm_backend *backend,
    const nalloc_geometry_layout *layout, uint16_t page_count,
    nalloc_page_id *first_page) {
  if (shard == NULL || backend == NULL || layout == NULL ||
      first_page == NULL || page_count == 0U ||
      page_count > NALLOC_CHUNK_PAGES) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  nalloc_page_id result = nalloc_page_id_invalid();
  nalloc_page_pool_shard_lock(shard);
  if (!nalloc_page_pool_shard_context_is_valid(shard, layout)) {
    nalloc_page_pool_shard_unlock(shard);
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  nalloc_chunk_page_bitmap *const records =
      nalloc_page_pool_records(shard, layout);
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  bool opened = false;
  if (!nalloc_chunk_directory_find(&shard->directory, records, page_count,
                                   &chunk)) {
    if (!nalloc_chunk_directory_find_closed(&shard->directory, &chunk)) {
      nalloc_page_pool_shard_unlock(shard);
      return NALLOC_VM_OUT_OF_MEMORY;
    }
    if (nalloc_page_pool_chunk_valid_pages(layout, chunk) < page_count) {
      nalloc_page_pool_shard_unlock(shard);
      return NALLOC_VM_OUT_OF_MEMORY;
    }
    const nalloc_vm_status status = nalloc_page_pool_open_chunk_locked(
        shard, backend, layout, chunk, records);
    if (status != NALLOC_VM_OK) {
      nalloc_page_pool_shard_unlock(shard);
      return status;
    }
    opened = true;
  }
  const bool allocated = nalloc_page_pool_allocate_from_chunk_locked(
      shard, layout, records, chunk, page_count, &result);
  if (!allocated && opened) {
    (void)nalloc_chunk_directory_close_empty(&shard->directory, chunk);
  }
  nalloc_page_pool_shard_unlock(shard);
  if (!allocated) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  *first_page = result;
  return NALLOC_VM_OK;
}

bool nalloc_page_pool_shard_release_run_checked(
    nalloc_page_pool_shard *shard, const nalloc_geometry_layout *layout,
    nalloc_page_id first_page, uint16_t page_count) {
  if (shard == NULL || layout == NULL || !nalloc_page_id_is_valid(first_page) ||
      page_count == 0U || page_count > NALLOC_CHUNK_PAGES ||
      first_page.value >= layout->geometry.page_count) {
    return false;
  }
  nalloc_page_pool_shard_lock(shard);
  if (!nalloc_page_pool_shard_context_is_valid(shard, layout)) {
    nalloc_page_pool_shard_unlock(shard);
    return false;
  }
  const nalloc_chunk_id chunk = nalloc_geometry_chunk_id_unchecked(first_page);
  if (chunk.value < shard->directory.first_chunk.value ||
      chunk.value >=
          shard->directory.first_chunk.value + shard->directory.chunk_count ||
      nalloc_chunk_directory_category(&shard->directory, chunk) ==
          NALLOC_CHUNK_CLOSED) {
    nalloc_page_pool_shard_unlock(shard);
    return false;
  }
  const nalloc_chunk_page_id local_page =
      nalloc_geometry_page_in_chunk_unchecked(first_page);
  const uint16_t local =
      (uint16_t)(chunk.value - shard->directory.first_chunk.value);
  nalloc_chunk_page_bitmap *const records =
      nalloc_page_pool_records(shard, layout);
  nalloc_chunk_page_bitmap previous = records[local];
  const bool released =
      nalloc_chunk_page_bitmap_release_run_checked(&records[local], local_page,
                                                   page_count) &&
      nalloc_chunk_directory_update(&shard->directory, records, chunk);
  if (!released) {
    records[local] = previous;
    (void)nalloc_chunk_directory_update(&shard->directory, records, chunk);
  }
  nalloc_page_pool_shard_unlock(shard);
  return released;
}

static bool nalloc_page_pool_shard_state_locked(
    nalloc_page_pool_shard *shard, const nalloc_geometry_layout *layout,
    nalloc_page_pool_shard_snapshot *snapshot, bool validate) {
  if (!nalloc_page_pool_shard_context_is_valid(shard, layout) ||
      !nalloc_hierarchical_bitmap_is_canonical(
          &shard->committed_descriptor_pages)) {
    return false;
  }
  const uint8_t chunk_units =
      nalloc_page_pool_chunk_record_unit_count(shard, layout);
  const uint8_t valid_chunk_mask = (uint8_t)nalloc_u64_low_bits(chunk_units);
  if ((shard->committed_chunk_record_page_mask & ~valid_chunk_mask) != 0U) {
    return false;
  }
  nalloc_chunk_page_bitmap *const records =
      nalloc_page_pool_records(shard, layout);
  if (records == NULL || (validate && !nalloc_chunk_directory_is_canonical(
                                          &shard->directory, records))) {
    return false;
  }

  nalloc_page_pool_shard_snapshot result = {0};
  result.committed_chunk_record_pages = (uint16_t)nalloc_u64_population_count(
      shard->committed_chunk_record_page_mask);
  for (uint8_t word = 0U; word < NALLOC_HIERARCHICAL_BITMAP_WORDS; ++word) {
    result.committed_descriptor_pages =
        (uint16_t)(result.committed_descriptor_pages +
                   nalloc_u64_population_count(
                       shard->committed_descriptor_pages.words[word]));
  }
  for (uint16_t local = 0U; local < shard->directory.chunk_count; ++local) {
    const nalloc_chunk_id chunk = nalloc_chunk_id_make(
        shard->directory.first_chunk.value + (uint32_t)local);
    if (nalloc_chunk_directory_category(&shard->directory, chunk) ==
        NALLOC_CHUNK_CLOSED) {
      continue;
    }
    const uint8_t record_unit =
        (uint8_t)(((size_t)local * NALLOC_GEOMETRY_CHUNK_RECORD_BYTES) /
                  layout->page_size);
    const uint16_t descriptor_unit =
        (uint16_t)(((size_t)local * NALLOC_CHUNK_DESCRIPTOR_BYTES) /
                   layout->page_size);
    if ((shard->committed_chunk_record_page_mask &
         (uint8_t)(UINT8_C(1) << record_unit)) == 0U ||
        !nalloc_hierarchical_bitmap_contains(&shard->committed_descriptor_pages,
                                             descriptor_unit)) {
      return false;
    }
    const uint16_t available =
        nalloc_chunk_page_bitmap_available(&records[local]);
    if (available > records[local].valid_page_count) {
      return false;
    }
    ++result.open_chunks;
    result.available_pages += available;
    result.allocated_pages += records[local].valid_page_count - available;
  }
  const size_t committed_units = (size_t)result.committed_descriptor_pages +
                                 (size_t)result.committed_chunk_record_pages;
  if (!nalloc_size_multiply_checked(committed_units, layout->page_size,
                                    &result.committed_metadata_bytes)) {
    return false;
  }
  if (snapshot != NULL) {
    *snapshot = result;
  }
  return true;
}

bool nalloc_page_pool_shard_snapshot_read(
    nalloc_page_pool_shard *shard, const nalloc_geometry_layout *layout,
    nalloc_page_pool_shard_snapshot *snapshot) {
  if (shard == NULL || snapshot == NULL) {
    return false;
  }
  nalloc_page_pool_shard_lock(shard);
  const bool result =
      nalloc_page_pool_shard_state_locked(shard, layout, snapshot, true);
  nalloc_page_pool_shard_unlock(shard);
  return result;
}

bool nalloc_page_pool_shard_is_canonical(nalloc_page_pool_shard *shard,
                                         const nalloc_geometry_layout *layout) {
  if (shard == NULL) {
    return false;
  }
  nalloc_page_pool_shard_lock(shard);
  const bool result =
      nalloc_page_pool_shard_state_locked(shard, layout, NULL, true);
  nalloc_page_pool_shard_unlock(shard);
  return result;
}
