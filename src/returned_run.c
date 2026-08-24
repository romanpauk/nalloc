#include "nalloc/internal/returned_run.h"

typedef struct {
  nalloc_run_head_record *record;
  nalloc_run_head_stamp stamp;
  nalloc_run_head_fields fields;
  nalloc_page_id next;
} nalloc_returned_run_entry;

static nalloc_returned_run_result
nalloc_returned_run_make_result(nalloc_returned_run_outcome outcome,
                                uint16_t reclaimed_count) {
  return (nalloc_returned_run_result){reclaimed_count, outcome, 0U};
}

static bool nalloc_returned_run_fields_fit(const nalloc_geometry_layout *layout,
                                           nalloc_page_id page,
                                           nalloc_run_head_fields fields) {
  size_t span_bytes = 0U;
  uintptr_t head_address = 0U;
  uintptr_t user_address = 0U;
  if (layout == NULL ||
      !nalloc_size_multiply_checked((size_t)fields.page_count,
                                    layout->page_size, &span_bytes) ||
      (size_t)fields.returned_offset >= span_bytes ||
      (size_t)fields.usable_size > span_bytes - fields.returned_offset ||
      !nalloc_geometry_page_address_checked(&layout->geometry, page,
                                            &head_address) ||
      !nalloc_uintptr_add_checked(
          head_address, (uintptr_t)fields.returned_offset, &user_address)) {
    return false;
  }
  const uintptr_t alignment = (uintptr_t)1U
                              << (unsigned int)fields.alignment_shift;
  return (user_address & (alignment - (uintptr_t)1U)) == 0U;
}

static bool nalloc_returned_run_entry_read(const nalloc_page_arena *arena,
                                           const nalloc_geometry_layout *layout,
                                           nalloc_returned_run_source source,
                                           nalloc_page_id page,
                                           nalloc_returned_run_entry *entry) {
  nalloc_run_head_snapshot snapshot;
  if (arena == NULL || layout == NULL || source.resolve == NULL ||
      entry == NULL || !nalloc_page_id_is_valid(page) ||
      page.value >= layout->geometry.page_count ||
      !source.resolve(source.context, page, &entry->record) ||
      entry->record == NULL ||
      !nalloc_run_head_snapshot_read(entry->record, &snapshot) ||
      snapshot.state != NALLOC_RUN_HEAD_RETURNED ||
      !nalloc_owner_token_equal(snapshot.owner, arena->owner)) {
    return false;
  }
  entry->stamp = (nalloc_run_head_stamp){snapshot.owner, snapshot.generation};
  if (!nalloc_run_head_fields_read(entry->record, entry->stamp,
                                   NALLOC_RUN_HEAD_RETURNED, &entry->fields) ||
      !nalloc_run_head_returned_next_read(entry->record, entry->stamp,
                                          &entry->next) ||
      !nalloc_returned_run_fields_fit(layout, page, entry->fields) ||
      !nalloc_page_arena_described_page_run_is_canonical(
          arena, layout, page, entry->fields.page_count)) {
    return false;
  }
  return true;
}

nalloc_returned_run_result nalloc_returned_run_reclaim_chain(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_returned_run_source source, nalloc_page_id first_run) {
  if (arena == NULL || layout == NULL || source.resolve == NULL ||
      !nalloc_page_arena_structure_is_canonical(arena, layout)) {
    return nalloc_returned_run_make_result(NALLOC_RETURNED_RUN_INVALID, 0U);
  }
  nalloc_page_id page = first_run;
  uint16_t chain_count = 0U;
  while (nalloc_page_id_is_valid(page) &&
         chain_count < NALLOC_RETURNED_RUN_CHAIN_CAPACITY) {
    nalloc_returned_run_entry entry;
    if (!nalloc_returned_run_entry_read(arena, layout, source, page, &entry)) {
      return nalloc_returned_run_make_result(NALLOC_RETURNED_RUN_CORRUPT, 0U);
    }
    page = entry.next;
    ++chain_count;
  }
  if (nalloc_page_id_is_valid(page)) {
    return nalloc_returned_run_make_result(NALLOC_RETURNED_RUN_CORRUPT, 0U);
  }

  page = first_run;
  uint16_t reclaimed = 0U;
  while (reclaimed < chain_count) {
    nalloc_returned_run_entry entry;
    if (!nalloc_returned_run_entry_read(arena, layout, source, page, &entry) ||
        nalloc_run_head_begin_retire(entry.record, entry.stamp,
                                     NALLOC_RUN_HEAD_RETURNED) !=
            NALLOC_RUN_HEAD_OK) {
      return nalloc_returned_run_make_result(NALLOC_RETURNED_RUN_QUARANTINED,
                                             reclaimed);
    }
    if (!nalloc_page_arena_release_described_run_checked(
            arena, layout, page, entry.fields.page_count)) {
      (void)nalloc_run_head_quarantine(entry.record, entry.stamp,
                                       NALLOC_RUN_HEAD_RETIRING);
      return nalloc_returned_run_make_result(NALLOC_RETURNED_RUN_QUARANTINED,
                                             reclaimed);
    }
    if (nalloc_run_head_finish_retire(entry.record, entry.stamp) !=
        NALLOC_RUN_HEAD_OK) {
      (void)nalloc_run_head_quarantine(entry.record, entry.stamp,
                                       NALLOC_RUN_HEAD_RETIRING);
      return nalloc_returned_run_make_result(NALLOC_RETURNED_RUN_QUARANTINED,
                                             reclaimed);
    }
    page = entry.next;
    ++reclaimed;
  }
  return nalloc_returned_run_make_result(NALLOC_RETURNED_RUN_OK, reclaimed);
}
