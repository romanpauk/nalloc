#include "nalloc/internal/chunk_directory.h"

#include <string.h>

#include "nalloc/internal/bits.h"

static bool
nalloc_chunk_directory_local_index(const nalloc_chunk_directory *directory,
                                   nalloc_chunk_id chunk,
                                   uint16_t *local_index) {
  if (directory == NULL || local_index == NULL ||
      !nalloc_chunk_id_is_valid(chunk) ||
      chunk.value < directory->first_chunk.value) {
    return false;
  }
  const uint32_t offset = chunk.value - directory->first_chunk.value;
  if (offset >= directory->chunk_count) {
    return false;
  }
  *local_index = (uint16_t)offset;
  return true;
}

static nalloc_hierarchical_bitmap *
nalloc_chunk_directory_category_bitmap(nalloc_chunk_directory *directory,
                                       nalloc_chunk_category category) {
  return &directory->categories[category - UINT8_C(1)];
}

static const nalloc_hierarchical_bitmap *
nalloc_chunk_directory_category_bitmap_const(
    const nalloc_chunk_directory *directory, nalloc_chunk_category category) {
  return &directory->categories[category - UINT8_C(1)];
}

const char *nalloc_chunk_category_name(nalloc_chunk_category category) {
  switch (category) {
  case NALLOC_CHUNK_CLOSED:
    return "closed";
  case NALLOC_CHUNK_FULL:
    return "full";
  case NALLOC_CHUNK_PARTIAL:
    return "partial";
  case NALLOC_CHUNK_EMPTY:
    return "empty";
  default:
    return "invalid";
  }
}

bool nalloc_chunk_directory_initialize(nalloc_chunk_directory *directory,
                                       nalloc_chunk_id first_chunk,
                                       uint16_t chunk_count) {
  if (directory == NULL || !nalloc_chunk_id_is_valid(first_chunk) ||
      chunk_count == 0U || chunk_count > NALLOC_CHUNK_DIRECTORY_CAPACITY ||
      first_chunk.value >
          NALLOC_CHUNK_ID_INVALID_VALUE - (uint32_t)chunk_count) {
    return false;
  }
  *directory = (nalloc_chunk_directory){0};
  directory->first_chunk = first_chunk;
  directory->chunk_count = chunk_count;
  for (uint8_t category = 0U; category < NALLOC_CHUNK_DIRECTORY_CATEGORY_COUNT;
       ++category) {
    if (!nalloc_hierarchical_bitmap_initialize(&directory->categories[category],
                                               chunk_count)) {
      *directory = (nalloc_chunk_directory){0};
      return false;
    }
  }
  return true;
}

nalloc_chunk_category
nalloc_chunk_directory_category(const nalloc_chunk_directory *directory,
                                nalloc_chunk_id chunk) {
  uint16_t local = 0U;
  if (!nalloc_chunk_directory_local_index(directory, chunk, &local)) {
    return NALLOC_CHUNK_CLOSED;
  }
  for (uint8_t category = NALLOC_CHUNK_FULL; category <= NALLOC_CHUNK_EMPTY;
       ++category) {
    if (nalloc_hierarchical_bitmap_contains(
            nalloc_chunk_directory_category_bitmap_const(directory, category),
            local)) {
      return category;
    }
  }
  return NALLOC_CHUNK_CLOSED;
}

static uint16_t
nalloc_chunk_directory_partial_leaf(const nalloc_chunk_directory *directory,
                                    const nalloc_chunk_page_bitmap *records,
                                    uint16_t local) {
  return nalloc_hierarchical_bitmap_contains(
             nalloc_chunk_directory_category_bitmap_const(directory,
                                                          NALLOC_CHUNK_PARTIAL),
             local)
             ? records[local].free_longest
             : 0U;
}

static void nalloc_chunk_directory_update_partial_tree(
    nalloc_chunk_directory *directory, const nalloc_chunk_page_bitmap *records,
    uint16_t local) {
  uint16_t node = (uint16_t)(UINT16_C(127) + local / UINT16_C(2));
  const uint16_t first_leaf = (uint16_t)((node - UINT16_C(127)) * UINT16_C(2));
  const uint16_t left =
      nalloc_chunk_directory_partial_leaf(directory, records, first_leaf);
  const uint16_t right =
      first_leaf + UINT16_C(1) < directory->chunk_count
          ? nalloc_chunk_directory_partial_leaf(
                directory, records, (uint16_t)(first_leaf + UINT16_C(1)))
          : 0U;
  directory->partial_max_run[node] = left > right ? left : right;

  while (node > 0U) {
    node = (uint16_t)((node - UINT16_C(1)) / UINT16_C(2));
    const uint16_t left_node = (uint16_t)(node * UINT16_C(2) + UINT16_C(1));
    const uint16_t left_max = directory->partial_max_run[left_node];
    const uint16_t right_max =
        directory->partial_max_run[(uint16_t)(left_node + UINT16_C(1))];
    directory->partial_max_run[node] =
        left_max > right_max ? left_max : right_max;
  }
}

static nalloc_chunk_category
nalloc_chunk_directory_record_category(const nalloc_chunk_page_bitmap *record) {
  const uint16_t available = nalloc_chunk_page_bitmap_available(record);
  if (available == record->valid_page_count) {
    return NALLOC_CHUNK_EMPTY;
  }
  return available == 0U ? NALLOC_CHUNK_FULL : NALLOC_CHUNK_PARTIAL;
}

bool nalloc_chunk_directory_update(nalloc_chunk_directory *directory,
                                   const nalloc_chunk_page_bitmap *records,
                                   nalloc_chunk_id chunk) {
  uint16_t local = 0U;
  if (records == NULL ||
      !nalloc_chunk_directory_local_index(directory, chunk, &local) ||
      !nalloc_chunk_page_bitmap_is_canonical(&records[local])) {
    return false;
  }
  const nalloc_chunk_category category =
      nalloc_chunk_directory_record_category(&records[local]);
  for (uint8_t candidate = NALLOC_CHUNK_FULL; candidate <= NALLOC_CHUNK_EMPTY;
       ++candidate) {
    nalloc_hierarchical_bitmap *const bitmap =
        nalloc_chunk_directory_category_bitmap(directory, candidate);
    if (nalloc_hierarchical_bitmap_contains(bitmap, local)) {
      (void)nalloc_hierarchical_bitmap_clear(bitmap, local);
    }
  }
  if (!nalloc_hierarchical_bitmap_set(
          nalloc_chunk_directory_category_bitmap(directory, category), local)) {
    return false;
  }
  nalloc_chunk_directory_update_partial_tree(directory, records, local);
  return true;
}

bool nalloc_chunk_directory_close_empty(nalloc_chunk_directory *directory,
                                        nalloc_chunk_id chunk) {
  uint16_t local = 0U;
  if (!nalloc_chunk_directory_local_index(directory, chunk, &local)) {
    return false;
  }
  return nalloc_hierarchical_bitmap_clear(
      nalloc_chunk_directory_category_bitmap(directory, NALLOC_CHUNK_EMPTY),
      local);
}

bool nalloc_chunk_directory_find_closed(const nalloc_chunk_directory *directory,
                                        nalloc_chunk_id *chunk) {
  if (directory == NULL || chunk == NULL || directory->chunk_count == 0U ||
      directory->chunk_count > NALLOC_CHUNK_DIRECTORY_CAPACITY) {
    return false;
  }
  for (uint8_t word = 0U; word < NALLOC_HIERARCHICAL_BITMAP_WORDS; ++word) {
    const uint16_t first = (uint16_t)((uint16_t)word * UINT16_C(64));
    const uint16_t remaining = first < directory->chunk_count
                                   ? (uint16_t)(directory->chunk_count - first)
                                   : 0U;
    const uint64_t valid = nalloc_u64_low_bits((unsigned int)remaining);
    uint64_t open = 0U;
    for (uint8_t category = 0U;
         category < NALLOC_CHUNK_DIRECTORY_CATEGORY_COUNT; ++category) {
      open |= directory->categories[category].words[word];
    }
    const uint64_t closed = valid & ~open;
    if (closed != 0U) {
      const uint16_t local =
          (uint16_t)(first + nalloc_u64_trailing_zeroes(closed));
      *chunk = nalloc_chunk_id_make(directory->first_chunk.value + local);
      return true;
    }
  }
  return false;
}

static bool
nalloc_chunk_directory_find_partial(const nalloc_chunk_directory *directory,
                                    const nalloc_chunk_page_bitmap *records,
                                    uint16_t page_count, uint16_t *local) {
  if (directory->partial_max_run[0] < page_count) {
    return false;
  }
  uint16_t node = 0U;
  while (node < UINT16_C(127)) {
    const uint16_t left = (uint16_t)(node * UINT16_C(2) + UINT16_C(1));
    node = directory->partial_max_run[left] >= page_count
               ? left
               : (uint16_t)(left + UINT16_C(1));
  }
  const uint16_t first_leaf = (uint16_t)((node - UINT16_C(127)) * UINT16_C(2));
  if (first_leaf < directory->chunk_count &&
      nalloc_chunk_directory_partial_leaf(directory, records, first_leaf) >=
          page_count) {
    *local = first_leaf;
    return true;
  }
  const uint16_t second_leaf = (uint16_t)(first_leaf + UINT16_C(1));
  if (second_leaf < directory->chunk_count &&
      nalloc_chunk_directory_partial_leaf(directory, records, second_leaf) >=
          page_count) {
    *local = second_leaf;
    return true;
  }
  return false;
}

static bool
nalloc_chunk_directory_find_empty(const nalloc_chunk_directory *directory,
                                  const nalloc_chunk_page_bitmap *records,
                                  uint16_t page_count, uint16_t *local) {
  const nalloc_hierarchical_bitmap *const empty =
      nalloc_chunk_directory_category_bitmap_const(directory,
                                                   NALLOC_CHUNK_EMPTY);
  uint16_t candidate = 0U;
  while (nalloc_hierarchical_bitmap_find_at_or_after(empty, candidate,
                                                     &candidate)) {
    if (records[candidate].free_longest >= page_count) {
      *local = candidate;
      return true;
    }
    ++candidate;
  }
  return false;
}

bool nalloc_chunk_directory_find(const nalloc_chunk_directory *directory,
                                 const nalloc_chunk_page_bitmap *records,
                                 uint16_t page_count, nalloc_chunk_id *chunk) {
  if (directory == NULL || records == NULL || page_count == 0U ||
      page_count > NALLOC_CHUNK_PAGES || chunk == NULL) {
    return false;
  }
  uint16_t local = 0U;
  if (!nalloc_chunk_directory_find_partial(directory, records, page_count,
                                           &local) &&
      !nalloc_chunk_directory_find_empty(directory, records, page_count,
                                         &local)) {
    return false;
  }
  *chunk = nalloc_chunk_id_make(directory->first_chunk.value + local);
  return true;
}

bool nalloc_chunk_directory_is_canonical(
    const nalloc_chunk_directory *directory,
    const nalloc_chunk_page_bitmap *records) {
  if (directory == NULL || records == NULL || directory->chunk_count == 0U ||
      directory->chunk_count > NALLOC_CHUNK_DIRECTORY_CAPACITY ||
      !nalloc_chunk_id_is_valid(directory->first_chunk) ||
      directory->first_chunk.value >
          NALLOC_CHUNK_ID_INVALID_VALUE - (uint32_t)directory->chunk_count) {
    return false;
  }
  for (uint8_t category = NALLOC_CHUNK_FULL; category <= NALLOC_CHUNK_EMPTY;
       ++category) {
    if (!nalloc_hierarchical_bitmap_is_canonical(
            nalloc_chunk_directory_category_bitmap_const(directory,
                                                         category)) ||
        nalloc_chunk_directory_category_bitmap_const(directory, category)
                ->bit_count != directory->chunk_count) {
      return false;
    }
  }

  nalloc_chunk_directory expected = *directory;
  memset(expected.partial_max_run, 0, sizeof(expected.partial_max_run));
  for (uint16_t local = 0U; local < directory->chunk_count; ++local) {
    unsigned int memberships = 0U;
    nalloc_chunk_category category = NALLOC_CHUNK_CLOSED;
    for (uint8_t candidate = NALLOC_CHUNK_FULL; candidate <= NALLOC_CHUNK_EMPTY;
         ++candidate) {
      if (nalloc_hierarchical_bitmap_contains(
              nalloc_chunk_directory_category_bitmap_const(directory,
                                                           candidate),
              local)) {
        ++memberships;
        category = candidate;
      }
    }
    if (memberships > 1U) {
      return false;
    }
    if (category != NALLOC_CHUNK_CLOSED &&
        (!nalloc_chunk_page_bitmap_is_canonical(&records[local]) ||
         category != nalloc_chunk_directory_record_category(&records[local]))) {
      return false;
    }
    if (category == NALLOC_CHUNK_PARTIAL) {
      nalloc_chunk_directory_update_partial_tree(&expected, records, local);
    }
  }
  return memcmp(expected.partial_max_run, directory->partial_max_run,
                sizeof(directory->partial_max_run)) == 0;
}
