#include "nalloc/internal/large_zone.h"

const nalloc_large_zone_record
    nalloc_large_zone_records[NALLOC_LARGE_ZONE_COUNT] = {
#include "nalloc/internal/generated/large_zone_data.inc"
};

_Static_assert(sizeof(nalloc_large_zone_records) ==
                   (size_t)NALLOC_LARGE_ZONE_COUNT *
                       NALLOC_LARGE_ZONE_RECORD_BYTES,
               "large-zone table byte cost must remain explicit");

const nalloc_large_zone_record *
nalloc_large_zone_try_record(nalloc_large_zone_id zone) {
  return nalloc_large_zone_id_is_valid(zone) &&
                 zone.value < NALLOC_LARGE_ZONE_COUNT
             ? nalloc_large_zone_record_for(zone)
             : NULL;
}

bool nalloc_large_zone_record_is_canonical(
    nalloc_large_zone_id zone, const nalloc_large_zone_record *record) {
  if (record == NULL || !nalloc_large_zone_id_is_valid(zone) ||
      zone.value >= NALLOC_LARGE_ZONE_COUNT || record->usable_pages == 0U ||
      record->reserved != 0U) {
    return false;
  }
  const uint32_t expected_stride =
      (record->usable_pages + NALLOC_LARGE_ZONE_CHUNK_PAGES - UINT32_C(1)) /
      NALLOC_LARGE_ZONE_CHUNK_PAGES;
  if (expected_stride != record->stride_chunks ||
      nalloc_large_zone_usable_bytes(record) < NALLOC_LARGE_ZONE_MIN_BYTES ||
      nalloc_large_zone_usable_bytes(record) > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return false;
  }
  if (zone.value != 0U) {
    const nalloc_large_zone_record *const previous =
        nalloc_large_zone_record_for(
            nalloc_large_zone_id_make((uint8_t)(zone.value - UINT8_C(1))));
    if (previous->usable_pages >= record->usable_pages) {
      return false;
    }
  }
  return true;
}

bool nalloc_large_zone_try_map(size_t size, size_t alignment,
                               nalloc_large_zone_id *zone) {
  if (zone == NULL || size == 0U ||
      size > (size_t)NALLOC_LARGE_ZONE_MAX_BYTES ||
      !nalloc_size_is_power_of_two(alignment) ||
      alignment > (size_t)NALLOC_LARGE_ZONE_MAX_BYTES) {
    return false;
  }
  const nalloc_large_zone_id mapped = nalloc_large_zone_map(size, alignment);
  if (!nalloc_large_zone_id_is_valid(mapped)) {
    return false;
  }
  *zone = mapped;
  return true;
}

static bool
nalloc_large_zone_group_context_is_valid(const nalloc_large_zone_group *group) {
  if (group == NULL || !nalloc_chunk_id_is_valid(group->first_chunk) ||
      group->extent_count == 0U ||
      group->extent_count > NALLOC_LARGE_ZONE_GROUP_CAPACITY ||
      group->word_count !=
          nalloc_atomic_slot_claim_word_count(group->extent_count) ||
      group->reserved != 0U) {
    return false;
  }
  const nalloc_large_zone_record *const record =
      nalloc_large_zone_try_record(group->zone);
  return record != NULL && group->stride_chunks == record->stride_chunks &&
         group->first_chunk.value % group->stride_chunks == 0U;
}

static bool nalloc_large_zone_group_end_is_valid(nalloc_chunk_id first_chunk,
                                                 uint16_t extent_count,
                                                 uint16_t stride_chunks) {
  const uint64_t end_chunk = (uint64_t)first_chunk.value +
                             (uint64_t)extent_count * (uint64_t)stride_chunks;
  return end_chunk <= NALLOC_LARGE_ZONE_PAGE_ID_CHUNK_LIMIT;
}

bool nalloc_large_zone_group_atomics_are_lock_free(
    const nalloc_large_zone_group *group) {
  return group != NULL && atomic_is_lock_free(&group->searched) &&
         nalloc_atomic_slot_claim_atomics_are_lock_free(
             group->available_words, &group->nonempty_word_mask);
}

bool nalloc_large_zone_group_initialize(nalloc_large_zone_group *group,
                                        nalloc_large_zone_id zone,
                                        nalloc_chunk_id first_chunk,
                                        uint16_t extent_count) {
  const nalloc_large_zone_record *const record =
      nalloc_large_zone_try_record(zone);
  if (group == NULL || record == NULL ||
      !nalloc_large_zone_record_is_canonical(zone, record) ||
      !nalloc_chunk_id_is_valid(first_chunk) || extent_count == 0U ||
      extent_count > NALLOC_LARGE_ZONE_GROUP_CAPACITY ||
      first_chunk.value % record->stride_chunks != 0U ||
      !nalloc_large_zone_group_end_is_valid(first_chunk, extent_count,
                                            record->stride_chunks) ||
      !nalloc_atomic_slot_claim_initialize(
          group->available_words, &group->nonempty_word_mask, extent_count)) {
    return false;
  }
  group->first_chunk = first_chunk;
  group->extent_count = extent_count;
  group->stride_chunks = record->stride_chunks;
  group->zone = zone;
  group->word_count = nalloc_atomic_slot_claim_word_count(extent_count);
  group->reserved = 0U;
  atomic_init(&group->searched, UINT32_C(0));
  for (size_t index = 0U; index < sizeof(group->padding); ++index) {
    group->padding[index] = 0U;
  }
  return true;
}

static void
nalloc_large_zone_group_mark_searched(nalloc_large_zone_group *group) {
  if (atomic_load_explicit(&group->searched, memory_order_relaxed) == 0U) {
    atomic_store_explicit(&group->searched, UINT32_C(1), memory_order_relaxed);
  }
}

bool nalloc_large_zone_group_try_claim(nalloc_large_zone_group *group,
                                       nalloc_extent_id start_extent,
                                       nalloc_extent_id *claimed_extent,
                                       nalloc_page_id *anchor_page) {
  if (!nalloc_large_zone_group_context_is_valid(group) ||
      !nalloc_extent_id_is_valid(start_extent) ||
      start_extent.value >= group->extent_count || claimed_extent == NULL ||
      anchor_page == NULL) {
    return false;
  }
  const uint32_t base_page = group->first_chunk.value
                             << NALLOC_CHUNK_PAGE_SHIFT;
  const uint32_t stride_pages = (uint32_t)group->stride_chunks
                                << NALLOC_CHUNK_PAGE_SHIFT;
  nalloc_large_zone_group_mark_searched(group);
  if (!nalloc_slab_claim_shared_slot(
          group->available_words, &group->nonempty_word_mask,
          group->extent_count, group->word_count, start_extent.value, base_page,
          stride_pages, &anchor_page->value)) {
    return false;
  }
  claimed_extent->value =
      (uint16_t)((anchor_page->value - base_page) / stride_pages);
  return true;
}

bool nalloc_large_zone_group_try_claim_extent(nalloc_large_zone_group *group,
                                              nalloc_extent_id extent,
                                              nalloc_page_id *anchor_page) {
  if (!nalloc_large_zone_group_context_is_valid(group) ||
      !nalloc_extent_id_is_valid(extent) ||
      extent.value >= group->extent_count || anchor_page == NULL) {
    return false;
  }
  nalloc_large_zone_group_mark_searched(group);
  if (!nalloc_slab_claim_shared_slot_exact(
          group->available_words, &group->nonempty_word_mask, extent.value)) {
    return false;
  }
  const uint32_t chunk =
      group->first_chunk.value + (uint32_t)extent.value * group->stride_chunks;
  *anchor_page = nalloc_page_id_make(chunk << NALLOC_CHUNK_PAGE_SHIFT);
  return true;
}

bool nalloc_large_zone_group_claim_following(nalloc_large_zone_group *group,
                                             nalloc_extent_id first_extent,
                                             uint16_t requested_count,
                                             uint16_t *claimed_count) {
  if (!nalloc_large_zone_group_context_is_valid(group) ||
      !nalloc_extent_id_is_valid(first_extent) || claimed_count == NULL ||
      requested_count == 0U ||
      requested_count > NALLOC_LARGE_ZONE_GROUP_CAPACITY ||
      first_extent.value >= group->extent_count) {
    return false;
  }
  uint16_t count = 1U;
  while (count < requested_count &&
         count < (uint16_t)(group->extent_count - first_extent.value)) {
    const uint16_t extent = (uint16_t)(first_extent.value + count);
    if (!nalloc_slab_claim_shared_slot_exact(
            group->available_words, &group->nonempty_word_mask, extent)) {
      break;
    }
    ++count;
  }
  *claimed_count = count;
  return true;
}

bool nalloc_large_zone_group_extent_for_anchor(
    const nalloc_large_zone_group *group, nalloc_page_id anchor_page,
    nalloc_extent_id *extent) {
  if (!nalloc_large_zone_group_context_is_valid(group) || extent == NULL ||
      !nalloc_page_id_is_valid(anchor_page) ||
      (anchor_page.value & (NALLOC_CHUNK_PAGES - UINT32_C(1))) != 0U) {
    return false;
  }
  const uint32_t chunk = anchor_page.value >> NALLOC_CHUNK_PAGE_SHIFT;
  if (chunk < group->first_chunk.value) {
    return false;
  }
  const uint32_t offset = chunk - group->first_chunk.value;
  if (offset % group->stride_chunks != 0U) {
    return false;
  }
  const uint32_t local = offset / group->stride_chunks;
  if (local >= group->extent_count) {
    return false;
  }
  *extent = nalloc_extent_id_make((uint16_t)local);
  return true;
}

bool nalloc_large_zone_try_group_release(nalloc_large_zone_group *group,
                                         nalloc_page_id anchor_page) {
  nalloc_extent_id extent = nalloc_extent_id_invalid();
  return nalloc_large_zone_group_extent_for_anchor(group, anchor_page,
                                                   &extent) &&
         nalloc_atomic_slot_claim_release(
             group->available_words, &group->nonempty_word_mask, extent.value);
}

bool nalloc_large_zone_group_snapshot_read(
    const nalloc_large_zone_group *group,
    nalloc_large_zone_snapshot *snapshot) {
  if (!nalloc_large_zone_group_context_is_valid(group) || snapshot == NULL) {
    return false;
  }
  nalloc_atomic_slot_claim_snapshot slots;
  nalloc_atomic_slot_claim_snapshot_read(
      group->available_words, &group->nonempty_word_mask, group->extent_count,
      group->word_count, &slots);
  *snapshot = (nalloc_large_zone_snapshot){0};
  snapshot->first_chunk = group->first_chunk;
  snapshot->extent_count = slots.slot_count;
  snapshot->available_count = slots.available_count;
  snapshot->stride_chunks = group->stride_chunks;
  snapshot->nonempty_word_mask = slots.nonempty_word_mask;
  snapshot->zone = group->zone;
  snapshot->word_count = slots.word_count;
  snapshot->searched =
      (uint8_t)atomic_load_explicit(&group->searched, memory_order_relaxed);
  for (uint8_t word = 0U; word < NALLOC_LARGE_ZONE_GROUP_WORDS; ++word) {
    snapshot->available_words[word] = slots.available_words[word];
  }
  return true;
}

bool nalloc_large_zone_group_is_canonical(
    const nalloc_large_zone_group *group) {
  const uint32_t searched =
      group == NULL
          ? UINT32_MAX
          : atomic_load_explicit(&group->searched, memory_order_relaxed);
  if (!nalloc_large_zone_group_context_is_valid(group) ||
      searched > UINT32_C(1) ||
      !nalloc_large_zone_group_end_is_valid(
          group->first_chunk, group->extent_count, group->stride_chunks) ||
      !nalloc_atomic_slot_claim_is_canonical(
          group->available_words, &group->nonempty_word_mask,
          group->extent_count, group->word_count)) {
    return false;
  }
  for (size_t index = 0U; index < sizeof(group->padding); ++index) {
    if (group->padding[index] != 0U) {
      return false;
    }
  }
  return true;
}
