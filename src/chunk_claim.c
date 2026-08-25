#include "nalloc/internal/chunk_claim.h"

#include "nalloc/internal/atomic_slot_claim.h"

static bool nalloc_chunk_claim_dimensions_are_valid(nalloc_chunk_id first_chunk,
                                                    uint16_t chunk_count) {
  return nalloc_chunk_id_is_valid(first_chunk) && chunk_count != 0U &&
         chunk_count <= NALLOC_CHUNK_CLAIM_CAPACITY &&
         first_chunk.value % NALLOC_CHUNK_CLAIM_CAPACITY == 0U &&
         first_chunk.value <= UINT32_MAX - (uint32_t)chunk_count;
}

static bool nalloc_chunk_claim_group_context_is_valid(
    const nalloc_chunk_claim_group *group) {
  return group != NULL &&
         nalloc_chunk_claim_dimensions_are_valid(group->first_chunk,
                                                 group->chunk_count) &&
         group->word_count ==
             nalloc_atomic_slot_claim_word_count(group->chunk_count);
}

bool nalloc_chunk_claim_group_atomics_are_lock_free(
    const nalloc_chunk_claim_group *group) {
  return group != NULL &&
         nalloc_atomic_slot_claim_atomics_are_lock_free_unchecked(
             group->available_words, &group->nonempty_word_mask);
}

bool nalloc_chunk_claim_group_initialize(nalloc_chunk_claim_group *group,
                                         nalloc_chunk_id first_chunk,
                                         uint16_t chunk_count) {
  if (group == NULL ||
      !nalloc_chunk_claim_dimensions_are_valid(first_chunk, chunk_count)) {
    return false;
  }
  const uint8_t word_count = nalloc_atomic_slot_claim_word_count(chunk_count);
  if (!nalloc_atomic_slot_claim_initialize_unchecked(
          group->available_words, &group->nonempty_word_mask, chunk_count)) {
    return false;
  }
  group->first_chunk = first_chunk;
  group->chunk_count = chunk_count;
  group->word_count = word_count;
  group->reserved = 0U;
  for (size_t index = 0U; index < sizeof(group->padding); ++index) {
    group->padding[index] = 0U;
  }
  return true;
}

bool nalloc_chunk_claim_group_try_claim(nalloc_chunk_claim_group *group,
                                        uint16_t start_local,
                                        nalloc_chunk_id *claimed_chunk) {
  if (!nalloc_chunk_claim_group_context_is_valid(group) ||
      claimed_chunk == NULL || start_local >= group->chunk_count) {
    return false;
  }
  return nalloc_atomic_slot_claim_try_mapped_unchecked(
      group->available_words, &group->nonempty_word_mask, group->chunk_count,
      group->word_count, start_local, group->first_chunk.value, UINT32_C(1),
      &claimed_chunk->value);
}

bool nalloc_chunk_claim_group_release_checked(nalloc_chunk_claim_group *group,
                                              nalloc_chunk_id chunk) {
  if (!nalloc_chunk_claim_group_context_is_valid(group) ||
      !nalloc_chunk_id_is_valid(chunk) ||
      chunk.value < group->first_chunk.value) {
    return false;
  }
  const uint32_t local = chunk.value - group->first_chunk.value;
  if (local >= group->chunk_count) {
    return false;
  }
  return nalloc_atomic_slot_claim_release_unchecked(
      group->available_words, &group->nonempty_word_mask, (uint16_t)local);
}

bool nalloc_chunk_claim_group_has_available(
    const nalloc_chunk_claim_group *group) {
  if (!nalloc_chunk_claim_group_context_is_valid(group)) {
    return false;
  }
  return nalloc_atomic_slot_claim_has_available_unchecked(
      group->available_words, group->word_count);
}

bool nalloc_chunk_claim_group_snapshot_read(
    const nalloc_chunk_claim_group *group,
    nalloc_chunk_claim_snapshot *snapshot) {
  if (!nalloc_chunk_claim_group_context_is_valid(group) || snapshot == NULL) {
    return false;
  }
  nalloc_atomic_slot_claim_snapshot slots;
  nalloc_atomic_slot_claim_snapshot_read_unchecked(
      group->available_words, &group->nonempty_word_mask, group->chunk_count,
      group->word_count, &slots);
  *snapshot = (nalloc_chunk_claim_snapshot){0};
  snapshot->first_chunk = group->first_chunk;
  snapshot->chunk_count = slots.slot_count;
  snapshot->available_count = slots.available_count;
  snapshot->nonempty_word_mask = slots.nonempty_word_mask;
  snapshot->word_count = slots.word_count;
  for (uint8_t word = 0U; word < NALLOC_CHUNK_CLAIM_WORDS; ++word) {
    snapshot->available_words[word] = slots.available_words[word];
  }
  return true;
}

bool nalloc_chunk_claim_group_is_canonical(
    const nalloc_chunk_claim_group *group) {
  return nalloc_chunk_claim_group_context_is_valid(group) &&
         nalloc_atomic_slot_claim_is_canonical_unchecked(
             group->available_words, &group->nonempty_word_mask,
             group->chunk_count, group->word_count);
}
