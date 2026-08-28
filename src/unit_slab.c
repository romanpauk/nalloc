#include "nalloc/internal/unit_slab.h"

#include "nalloc/internal/bits.h"

static bool
nalloc_unit_slab_words_are_out_of_shape(const uint64_t *returned_words,
                                        uint16_t cell_count) {
  if (cell_count == NALLOC_UNIT_SLAB_MAX_CELLS) {
    return false;
  }
  const uint8_t last_word =
      (uint8_t)((cell_count - UINT16_C(1)) / NALLOC_BITMAP_WORD_BITS);
  const uint16_t first_cell =
      (uint16_t)((uint16_t)last_word * NALLOC_BITMAP_WORD_BITS);
  const uint64_t valid =
      nalloc_u64_low_bits((unsigned int)(cell_count - first_cell));
  uint64_t invalid = returned_words[last_word] & ~valid;
  for (uint8_t word = (uint8_t)(last_word + UINT8_C(1));
       word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    invalid |= returned_words[word];
  }
  return invalid != 0U;
}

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
                                uint16_t cell_count, uint64_t *returned_words,
                                nalloc_unit_slab_drain_summary *summary) {
  if (local == NULL || remote == NULL || returned_words == NULL ||
      summary == NULL || cell_count == 0U ||
      cell_count > NALLOC_UNIT_SLAB_MAX_CELLS) {
    return false;
  }
  uint64_t overlap = 0U;
  for (uint8_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    const uint64_t local_word = local->returned_words[word];
    const uint64_t remote_word =
        nalloc_remote_bitmap_load_word_unchecked(remote, word);
    returned_words[word] = local_word | remote_word;
    overlap |= local_word & remote_word;
  }
  *summary = (nalloc_unit_slab_drain_summary){
      .overlap = overlap != 0U,
      .out_of_shape =
          nalloc_unit_slab_words_are_out_of_shape(returned_words, cell_count),
  };
  return true;
}

bool nalloc_unit_slab_drain_checked(nalloc_unit_slab_local_returns *local,
                                    nalloc_unit_slab_remote_returns *remote,
                                    uint16_t cell_count,
                                    uint64_t *returned_words,
                                    nalloc_unit_slab_drain_summary *summary) {
  if (local == NULL || remote == NULL || returned_words == NULL ||
      summary == NULL || cell_count == 0U ||
      cell_count > NALLOC_UNIT_SLAB_MAX_CELLS) {
    return false;
  }
  uint64_t overlap = 0U;
  for (uint8_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    const uint64_t local_word = local->returned_words[word];
    const uint64_t remote_word =
        nalloc_remote_bitmap_take_word_if_pending_unchecked(remote, word);
    returned_words[word] = local_word | remote_word;
    overlap |= local_word & remote_word;
  }
  *local = (nalloc_unit_slab_local_returns){0};
  *summary = (nalloc_unit_slab_drain_summary){
      .overlap = overlap != 0U,
      .out_of_shape =
          nalloc_unit_slab_words_are_out_of_shape(returned_words, cell_count),
  };
  return true;
}

bool nalloc_unit_slab_returns_snapshot_checked(
    const nalloc_unit_slab_local_returns *local,
    const nalloc_unit_slab_remote_returns *remote, uint16_t cell_count,
    uint64_t *returned_words, nalloc_unit_slab_drain_summary *summary) {
  return nalloc_unit_slab_snapshot_words(local, remote, cell_count,
                                         returned_words, summary);
}

bool nalloc_unit_slab_returned_words_are_empty(const uint64_t *returned_words) {
  if (returned_words == NULL) {
    return false;
  }
  uint64_t combined = 0U;
  for (uint8_t word = 0U; word < NALLOC_UNIT_SLAB_WORDS; ++word) {
    combined |= returned_words[word];
  }
  return combined == 0U;
}
