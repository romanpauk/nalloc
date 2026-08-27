#include "nalloc/internal/unit_slab.h"

#include "nalloc/internal/bits.h"

// Word and shape retain their compact production widths.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static uint64_t nalloc_unit_slab_valid_word(uint16_t cell_count, uint8_t word) {
  const uint16_t first = (uint16_t)((uint16_t)word * UINT16_C(64));
  if (first >= cell_count) {
    return UINT64_C(0);
  }
  return nalloc_u64_low_bits((unsigned int)(cell_count - first));
}
// NOLINTEND(bugprone-easily-swappable-parameters)

bool nalloc_unit_slab_initialize_private(
    nalloc_page_id anchor, nalloc_owner_token owner, uint32_t generation,
    uint16_t cell_count, uint8_t flags, nalloc_unit_slab_head *head,
    nalloc_unit_slab_local_returns *local,
    nalloc_unit_slab_remote_returns *remote) {
  if (head == NULL || local == NULL || remote == NULL ||
      !nalloc_page_id_is_valid(anchor) || !nalloc_owner_token_is_valid(owner) ||
      generation == 0U || cell_count == 0U ||
      cell_count > NALLOC_UNIT_SLAB_MAX_CELLS) {
    return false;
  }
  *local = (nalloc_unit_slab_local_returns){0};
  nalloc_remote_bitmap_initialize(remote);
  *head = (nalloc_unit_slab_head){
      .anchor = anchor,
      .owner = owner,
      .generation = generation,
      .cell_count = cell_count,
      .flags = flags,
      .reserved8 = 0U,
      .reserved = {0U, 0U},
  };
  return true;
}

bool nalloc_unit_slab_head_is_canonical(const nalloc_geometry *geometry,
                                        const nalloc_unit_slab_head *head) {
  if (geometry == NULL || head == NULL || geometry->page_count == 0U ||
      !nalloc_page_id_is_valid(head->anchor) ||
      head->anchor.value >= geometry->page_count ||
      !nalloc_owner_token_is_valid(head->owner) || head->generation == 0U ||
      head->cell_count == 0U || head->cell_count > NALLOC_UNIT_SLAB_MAX_CELLS) {
    return false;
  }
  if (head->reserved8 != NALLOC_UNIT_SLAB_SHAPE_VARIABLE ||
      head->reserved[0] != 0U || head->reserved[1] != 0U) {
    return false;
  }
  return head->cell_count <= geometry->page_count - head->anchor.value;
}

void nalloc_unit_slab_return_remote_unchecked(
    nalloc_unit_slab_remote_returns *remote, uint16_t start_cell) {
  nalloc_unit_slab_return_remote_unchecked_inline(remote, start_cell);
}

bool nalloc_unit_slab_return_local_checked(
    nalloc_unit_slab_local_returns *local, uint16_t cell_count,
    uint16_t start_cell) {
  if (local == NULL || cell_count == 0U ||
      cell_count > NALLOC_UNIT_SLAB_MAX_CELLS || start_cell >= cell_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(start_cell / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (start_cell % UINT16_C(64));
  if ((local->returned_words[word] & bit) != 0U) {
    return false;
  }
  local->returned_words[word] |= bit;
  return true;
}

bool nalloc_unit_slab_return_remote_checked(
    nalloc_unit_slab_remote_returns *remote, uint16_t cell_count,
    uint16_t start_cell) {
  if (remote == NULL || cell_count == 0U ||
      cell_count > NALLOC_UNIT_SLAB_MAX_CELLS || start_cell >= cell_count) {
    return false;
  }
  const uint64_t bit = UINT64_C(1) << (start_cell % UINT16_C(64));
  return (nalloc_remote_bitmap_return_cell_unchecked_inline(remote,
                                                            start_cell) &
          bit) == 0U;
}

static bool
nalloc_unit_slab_snapshot_words(const nalloc_unit_slab_local_returns *local,
                                const nalloc_unit_slab_remote_returns *remote,
                                uint16_t cell_count,
                                nalloc_unit_slab_drain_result *result) {
  if (local == NULL || remote == NULL || result == NULL || cell_count == 0U ||
      cell_count > NALLOC_UNIT_SLAB_MAX_CELLS) {
    return false;
  }
  nalloc_unit_slab_drain_result candidate = {0};
  for (uint8_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    const uint64_t local_word = local->returned_words[word];
    const uint64_t remote_word =
        nalloc_remote_bitmap_load_word_unchecked(remote, word);
    const uint64_t valid = nalloc_unit_slab_valid_word(cell_count, word);
    candidate.returned_words[word] = local_word | remote_word;
    candidate.returned_count =
        (uint16_t)(candidate.returned_count +
                   nalloc_u64_population_count(local_word | remote_word));
    candidate.overlap = candidate.overlap || (local_word & remote_word) != 0U;
    candidate.out_of_shape =
        candidate.out_of_shape || ((local_word | remote_word) & ~valid) != 0U;
  }
  *result = candidate;
  return true;
}

bool nalloc_unit_slab_drain_checked(nalloc_unit_slab_local_returns *local,
                                    nalloc_unit_slab_remote_returns *remote,
                                    uint16_t cell_count,
                                    nalloc_unit_slab_drain_result *result) {
  if (local == NULL || remote == NULL || result == NULL || cell_count == 0U ||
      cell_count > NALLOC_UNIT_SLAB_MAX_CELLS) {
    return false;
  }
  nalloc_unit_slab_drain_result candidate = {0};
  for (uint8_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    const uint64_t local_word = local->returned_words[word];
    const uint64_t remote_word =
        nalloc_remote_bitmap_take_word_unchecked(remote, word);
    const uint64_t valid = nalloc_unit_slab_valid_word(cell_count, word);
    candidate.returned_words[word] = local_word | remote_word;
    candidate.returned_count =
        (uint16_t)(candidate.returned_count +
                   nalloc_u64_population_count(local_word | remote_word));
    candidate.overlap = candidate.overlap || (local_word & remote_word) != 0U;
    candidate.out_of_shape =
        candidate.out_of_shape || ((local_word | remote_word) & ~valid) != 0U;
  }
  *local = (nalloc_unit_slab_local_returns){0};
  *result = candidate;
  return true;
}

bool nalloc_unit_slab_returns_snapshot_checked(
    const nalloc_unit_slab_local_returns *local,
    const nalloc_unit_slab_remote_returns *remote, uint16_t cell_count,
    nalloc_unit_slab_drain_result *result) {
  return nalloc_unit_slab_snapshot_words(local, remote, cell_count, result);
}
