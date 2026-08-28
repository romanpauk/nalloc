#include "nalloc/internal/slab.h"

#include "nalloc/internal/bits.h"

static bool nalloc_slab_words_are_out_of_shape(const uint64_t *returned_words,
                                               uint16_t slot_count) {
  if (slot_count == NALLOC_SLAB_MAX_SLOTS) {
    return false;
  }
  const uint8_t last_word =
      (uint8_t)((slot_count - UINT16_C(1)) / NALLOC_BITMAP_WORD_BITS);
  const uint16_t first_slot =
      (uint16_t)((uint16_t)last_word * NALLOC_BITMAP_WORD_BITS);
  const uint64_t valid =
      nalloc_u64_low_bits((unsigned int)(slot_count - first_slot));
  uint64_t invalid = returned_words[last_word] & ~valid;
  for (uint8_t word = (uint8_t)(last_word + UINT8_C(1));
       word < NALLOC_SLAB_WORDS; ++word) {
    invalid |= returned_words[word];
  }
  return invalid != 0U;
}

bool nalloc_slab_initialize_private(nalloc_page_id anchor,
                                    nalloc_owner_token owner,
                                    uint32_t generation, uint16_t slot_count,
                                    uint8_t flags, nalloc_slab_head *head,
                                    nalloc_slab_local_returns *local,
                                    nalloc_slab_remote_returns *remote) {
  if (head == NULL || local == NULL || remote == NULL ||
      !nalloc_page_id_is_valid(anchor) || !nalloc_owner_token_is_valid(owner) ||
      generation == 0U || slot_count == 0U ||
      slot_count > NALLOC_SLAB_MAX_SLOTS) {
    return false;
  }
  *local = (nalloc_slab_local_returns){0};
  nalloc_remote_bitmap_initialize(remote);
  *head = (nalloc_slab_head){
      .anchor = anchor,
      .owner = owner,
      .generation = generation,
      .slot_count = slot_count,
      .flags = flags,
      .reserved8 = 0U,
      .reserved = {0U, 0U},
  };
  return true;
}

bool nalloc_slab_head_is_canonical(const nalloc_geometry *geometry,
                                   const nalloc_slab_head *head) {
  if (geometry == NULL || head == NULL || geometry->page_count == 0U ||
      !nalloc_page_id_is_valid(head->anchor) ||
      head->anchor.value >= geometry->page_count ||
      !nalloc_owner_token_is_valid(head->owner) || head->generation == 0U ||
      head->slot_count == 0U || head->slot_count > NALLOC_SLAB_MAX_SLOTS) {
    return false;
  }
  if (head->reserved8 != NALLOC_SLAB_SHAPE_CONTIGUOUS ||
      head->reserved[0] != 0U || head->reserved[1] != 0U) {
    return false;
  }
  return head->slot_count <= geometry->page_count - head->anchor.value;
}

void nalloc_slab_return_remote(nalloc_slab_remote_returns *remote,
                               uint16_t start_slot) {
  nalloc_slab_return_remote_inline(remote, start_slot);
}

bool nalloc_slab_try_return_local(nalloc_slab_local_returns *local,
                                  uint16_t slot_count, uint16_t start_slot) {
  if (local == NULL || slot_count == 0U || slot_count > NALLOC_SLAB_MAX_SLOTS ||
      start_slot >= slot_count) {
    return false;
  }
  const uint8_t word = (uint8_t)(start_slot / UINT16_C(64));
  const uint64_t bit = UINT64_C(1) << (start_slot % UINT16_C(64));
  if ((local->returned_words[word] & bit) != 0U) {
    return false;
  }
  local->returned_words[word] |= bit;
  return true;
}

bool nalloc_slab_try_return_remote(nalloc_slab_remote_returns *remote,
                                   uint16_t slot_count, uint16_t start_slot) {
  if (remote == NULL || slot_count == 0U ||
      slot_count > NALLOC_SLAB_MAX_SLOTS || start_slot >= slot_count) {
    return false;
  }
  const uint64_t bit = UINT64_C(1) << (start_slot % UINT16_C(64));
  return (nalloc_remote_bitmap_return_slot_inline(remote, start_slot) & bit) ==
         0U;
}

static bool nalloc_slab_snapshot_words(const nalloc_slab_local_returns *local,
                                       const nalloc_slab_remote_returns *remote,
                                       uint16_t slot_count,
                                       uint64_t *returned_words,
                                       nalloc_slab_drain_summary *summary) {
  if (local == NULL || remote == NULL || returned_words == NULL ||
      summary == NULL || slot_count == 0U ||
      slot_count > NALLOC_SLAB_MAX_SLOTS) {
    return false;
  }
  uint64_t overlap = 0U;
  for (uint8_t word = 0U; word < NALLOC_SLAB_WORDS; ++word) {
    const uint64_t local_word = local->returned_words[word];
    const uint64_t remote_word = nalloc_remote_bitmap_load_word(remote, word);
    returned_words[word] = local_word | remote_word;
    overlap |= local_word & remote_word;
  }
  *summary = (nalloc_slab_drain_summary){
      .overlap = overlap != 0U,
      .out_of_shape =
          nalloc_slab_words_are_out_of_shape(returned_words, slot_count),
  };
  return true;
}

bool nalloc_slab_try_drain(nalloc_slab_local_returns *local,
                           nalloc_slab_remote_returns *remote,
                           uint16_t slot_count, uint64_t *returned_words,
                           nalloc_slab_drain_summary *summary) {
  if (local == NULL || remote == NULL || returned_words == NULL ||
      summary == NULL || slot_count == 0U ||
      slot_count > NALLOC_SLAB_MAX_SLOTS) {
    return false;
  }
  uint64_t overlap = 0U;
  for (uint8_t word = 0U; word < NALLOC_SLAB_WORDS; ++word) {
    const uint64_t local_word = local->returned_words[word];
    const uint64_t remote_word =
        nalloc_remote_bitmap_take_word_if_pending(remote, word);
    returned_words[word] = local_word | remote_word;
    overlap |= local_word & remote_word;
  }
  *local = (nalloc_slab_local_returns){0};
  *summary = (nalloc_slab_drain_summary){
      .overlap = overlap != 0U,
      .out_of_shape =
          nalloc_slab_words_are_out_of_shape(returned_words, slot_count),
  };
  return true;
}

bool nalloc_slab_try_returns_snapshot(const nalloc_slab_local_returns *local,
                                      const nalloc_slab_remote_returns *remote,
                                      uint16_t slot_count,
                                      uint64_t *returned_words,
                                      nalloc_slab_drain_summary *summary) {
  return nalloc_slab_snapshot_words(local, remote, slot_count, returned_words,
                                    summary);
}

bool nalloc_slab_returned_words_are_empty(const uint64_t *returned_words) {
  if (returned_words == NULL) {
    return false;
  }
  uint64_t combined = 0U;
  for (uint8_t word = 0U; word < NALLOC_SLAB_WORDS; ++word) {
    combined |= returned_words[word];
  }
  return combined == 0U;
}
