#include "nalloc/internal/active_slab.h"

#include <string.h>

/* Owner-only candidate links occupy bytes already reserved in each external
 * local slab record. Zero is the canonical unlinked representation; valid page
 * IDs are encoded as ID + 1 so page zero remains representable. */
typedef struct {
  uint32_t next_encoded;
  uint16_t expected_available;
  nalloc_slab_density_category expected_category;
  uint8_t reserved;
} nalloc_active_slab_partial_link;

_Static_assert(sizeof(nalloc_active_slab_partial_link) == 8U,
               "partial links remain compact");
_Static_assert(sizeof(((nalloc_local_bitmap *)0)->padding) >=
                   sizeof(nalloc_active_slab_partial_link),
               "partial links fit existing local-record padding");

static uint32_t nalloc_active_slab_page_encode(nalloc_page_id page) {
  return nalloc_page_id_is_valid(page) ? page.value + UINT32_C(1) : UINT32_C(0);
}

static nalloc_page_id nalloc_active_slab_page_decode(uint32_t encoded) {
  return encoded == 0U ? nalloc_page_id_invalid()
                       : nalloc_page_id_make(encoded - UINT32_C(1));
}

static bool nalloc_active_slab_link_category_is_valid(
    nalloc_slab_density_category category) {
  return category == NALLOC_SLAB_DENSITY_DENSE ||
         category == NALLOC_SLAB_DENSITY_EMPTY ||
         category == NALLOC_SLAB_DENSITY_SPARSE;
}

static nalloc_active_slab_partial_link
nalloc_active_slab_link_read(const nalloc_geometry_layout *layout,
                             nalloc_page_id anchor) {
  nalloc_active_slab_partial_link link;
  memcpy(&link, nalloc_slab_local_record_unchecked(layout, anchor)->padding,
         sizeof(link));
  return link;
}

static void
nalloc_active_slab_link_write(const nalloc_geometry_layout *layout,
                              nalloc_page_id anchor,
                              nalloc_active_slab_partial_link link) {
  memcpy(nalloc_slab_local_record_unchecked(layout, anchor)->padding, &link,
         sizeof(link));
}

static void nalloc_active_slab_link_reset(const nalloc_geometry_layout *layout,
                                          nalloc_page_id anchor) {
  nalloc_active_slab_link_write(layout, anchor,
                                (nalloc_active_slab_partial_link){0});
}

static bool
nalloc_active_slab_link_is_reset(nalloc_active_slab_partial_link link) {
  return link.next_encoded == 0U && link.expected_available == 0U &&
         link.expected_category == NALLOC_SLAB_DENSITY_FULL &&
         link.reserved == 0U;
}

static bool nalloc_active_slab_link_decode_checked(
    nalloc_active_slab_partial_link link, const nalloc_geometry_layout *layout,
    nalloc_page_id anchor, nalloc_page_id *next) {
  const nalloc_page_id candidate =
      nalloc_active_slab_page_decode(link.next_encoded);
  if (!nalloc_active_slab_link_category_is_valid(link.expected_category) ||
      link.reserved != 0U ||
      (nalloc_page_id_is_valid(candidate) &&
       (candidate.value >= layout->geometry.page_count ||
        nalloc_page_id_equal(candidate, anchor)))) {
    return false;
  }
  *next = candidate;
  return true;
}

static nalloc_slab_result
nalloc_active_slab_result(nalloc_slab_outcome outcome,
                          nalloc_vm_status operation_status) {
  return (nalloc_slab_result){outcome, operation_status};
}

bool nalloc_active_slab_table_initialize(nalloc_active_slab_table *table) {
  if (table == NULL) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    table->by_class[index] = nalloc_page_id_invalid();
    table->partial_hint[index] = nalloc_page_id_invalid();
  }
  table->rescan_class_mask = UINT64_C(0);
  return true;
}

bool nalloc_active_slab_table_is_canonical(
    const nalloc_active_slab_table *table,
    const nalloc_geometry_layout *layout) {
  if (table == NULL || layout == NULL || layout->geometry.page_count == 0U) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    const nalloc_page_id anchor = table->by_class[index];
    const nalloc_page_id hint = table->partial_hint[index];
    if ((nalloc_page_id_is_valid(anchor) &&
         anchor.value >= layout->geometry.page_count) ||
        (nalloc_page_id_is_valid(hint) &&
         hint.value >= layout->geometry.page_count) ||
        (nalloc_page_id_is_valid(anchor) &&
         nalloc_page_id_equal(anchor, hint))) {
      return false;
    }
  }
  return (table->rescan_class_mask & ~NALLOC_ACTIVE_SLAB_POLICY_MASK) == 0U;
}

static void
nalloc_active_slab_set_remote_cursor(nalloc_active_slab_table *table,
                                     uint16_t cursor) {
  table->rescan_class_mask =
      (table->rescan_class_mask & ~NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_MASK) |
      ((uint64_t)cursor << NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_SHIFT);
}

static bool nalloc_active_slab_cursor_for_page(const nalloc_page_arena *arena,
                                               nalloc_page_id page,
                                               uint16_t *cursor) {
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    if (page.value >= first && page.value - first < NALLOC_CHUNK_PAGES) {
      *cursor = (uint16_t)((uint16_t)entry * (uint16_t)NALLOC_CHUNK_PAGES +
                           (uint16_t)(page.value - first));
      return true;
    }
  }
  return false;
}

bool nalloc_active_slab_allocate_checked(const nalloc_active_slab_table *table,
                                         const nalloc_geometry_layout *layout,
                                         nalloc_owner_token owner,
                                         nalloc_class_id size_class,
                                         uintptr_t *address) {
  if (table == NULL || address == NULL ||
      nalloc_size_class_record_checked(size_class) == NULL) {
    return false;
  }
  const nalloc_page_id anchor = table->by_class[size_class.value];
  return nalloc_page_id_is_valid(anchor) &&
         nalloc_slab_allocate_local_checked(layout, owner, size_class, anchor,
                                            address);
}

bool nalloc_active_slab_return_local_checked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, uintptr_t address) {
  if (!nalloc_active_slab_table_is_canonical(table, layout)) {
    return false;
  }
  nalloc_slab_local_return returned;
  if (!nalloc_slab_return_local_routed_checked(layout, owner, address,
                                               &returned)) {
    return false;
  }
  nalloc_active_slab_note_return_unchecked(table, returned.size_class,
                                           returned.anchor, returned.was_full);
  return true;
}

static nalloc_active_slab_candidates nalloc_active_slab_no_candidates(void) {
  return (nalloc_active_slab_candidates){
      .dense = nalloc_page_id_invalid(),
      .empty = nalloc_page_id_invalid(),
      .sparse = nalloc_page_id_invalid(),
      .dense_available = UINT16_MAX,
      .sparse_available = UINT16_MAX,
      .dense_count = 0U,
      .empty_count = 0U,
      .sparse_count = 0U,
      .reserved = 0U,
  };
}

static void
nalloc_active_slab_consider(nalloc_active_slab_candidates *candidates,
                            nalloc_page_id anchor, uint16_t available,
                            nalloc_slab_density_category category) {
  if (category == NALLOC_SLAB_DENSITY_DENSE &&
      available < candidates->dense_available) {
    candidates->dense = anchor;
    candidates->dense_available = available;
  } else if (category == NALLOC_SLAB_DENSITY_SPARSE &&
             available < candidates->sparse_available) {
    candidates->sparse = anchor;
    candidates->sparse_available = available;
  } else if (category == NALLOC_SLAB_DENSITY_EMPTY &&
             !nalloc_page_id_is_valid(candidates->empty)) {
    candidates->empty = anchor;
  }
  if (category == NALLOC_SLAB_DENSITY_DENSE) {
    ++candidates->dense_count;
  } else if (category == NALLOC_SLAB_DENSITY_SPARSE) {
    ++candidates->sparse_count;
  } else if (category == NALLOC_SLAB_DENSITY_EMPTY) {
    ++candidates->empty_count;
  }
}

bool nalloc_active_slab_candidates_scan(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id excluded,
    const nalloc_slab_density_policy *policy,
    nalloc_active_slab_candidates *candidates) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_record_checked(size_class);
  if (candidates == NULL || size_record == NULL ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_slab_density_policy_is_canonical(
          policy, nalloc_size_class_slot_count(size_record))) {
    return false;
  }

  nalloc_active_slab_candidates candidate = nalloc_active_slab_no_candidates();
  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t remaining = layout->geometry.page_count - first;
    const uint16_t page_count = remaining < NALLOC_CHUNK_PAGES
                                    ? (uint16_t)remaining
                                    : (uint16_t)NALLOC_CHUNK_PAGES;
    for (uint16_t local = 0U; local < page_count; ++local) {
      const nalloc_page_id page = nalloc_page_id_make(first + local);
      if (nalloc_page_id_equal(page, excluded)) {
        continue;
      }
      uint16_t available = 0U;
      const nalloc_slab_probe_outcome probed = nalloc_slab_local_probe_checked(
          layout, arena->owner, size_class, page, &available);
      if (probed == NALLOC_SLAB_PROBE_INVALID) {
        return false;
      }
      if (probed != NALLOC_SLAB_PROBE_READY) {
        continue;
      }
      const nalloc_slab_density_category category =
          nalloc_slab_density_classify_unchecked(
              policy, nalloc_size_class_slot_count(size_record), available);
      nalloc_active_slab_consider(&candidate, page, available, category);
    }
  }
  *candidates = candidate;
  return true;
}

typedef struct {
  uint32_t head_encoded[NALLOC_BITMAP_MAX_SLOTS + 1U];
  uint32_t tail_encoded[NALLOC_BITMAP_MAX_SLOTS + 1U];
} nalloc_active_slab_partial_buckets;

typedef struct {
  nalloc_page_id head;
  nalloc_page_id tail;
} nalloc_active_slab_partial_chain;

_Static_assert(sizeof(nalloc_active_slab_partial_buckets) == 2056U,
               "repair buckets have a fixed cold-stack budget");
_Static_assert(sizeof(nalloc_active_slab_partial_chain) == 8U,
               "repair chain uses two compact IDs");

static bool
nalloc_active_slab_bucket_append(nalloc_active_slab_partial_buckets *buckets,
                                 const nalloc_geometry_layout *layout,
                                 nalloc_page_id anchor, uint16_t available,
                                 nalloc_slab_density_category category) {
  const nalloc_active_slab_partial_link link = {
      .next_encoded = 0U,
      .expected_available = available,
      .expected_category = category,
      .reserved = 0U,
  };
  nalloc_active_slab_link_write(layout, anchor, link);
  const uint32_t encoded = nalloc_active_slab_page_encode(anchor);
  if (buckets->head_encoded[available] == 0U) {
    buckets->head_encoded[available] = encoded;
  } else {
    const nalloc_page_id tail =
        nalloc_active_slab_page_decode(buckets->tail_encoded[available]);
    nalloc_active_slab_partial_link tail_link =
        nalloc_active_slab_link_read(layout, tail);
    if (!nalloc_active_slab_link_category_is_valid(
            tail_link.expected_category) ||
        tail_link.expected_available != available ||
        tail_link.next_encoded != 0U || tail_link.reserved != 0U) {
      return false;
    }
    tail_link.next_encoded = encoded;
    nalloc_active_slab_link_write(layout, tail, tail_link);
  }
  buckets->tail_encoded[available] = encoded;
  return true;
}

static bool nalloc_active_slab_chain_append_bucket(
    const nalloc_geometry_layout *layout,
    const nalloc_active_slab_partial_buckets *buckets, uint16_t available,
    nalloc_active_slab_partial_chain *chain) {
  const nalloc_page_id bucket_head =
      nalloc_active_slab_page_decode(buckets->head_encoded[available]);
  if (!nalloc_page_id_is_valid(bucket_head)) {
    return true;
  }
  const nalloc_page_id bucket_tail =
      nalloc_active_slab_page_decode(buckets->tail_encoded[available]);
  if (!nalloc_page_id_is_valid(bucket_tail)) {
    return false;
  }
  if (!nalloc_page_id_is_valid(chain->head)) {
    chain->head = bucket_head;
  } else {
    nalloc_active_slab_partial_link tail_link =
        nalloc_active_slab_link_read(layout, chain->tail);
    if (!nalloc_active_slab_link_category_is_valid(
            tail_link.expected_category) ||
        tail_link.next_encoded != 0U || tail_link.reserved != 0U) {
      return false;
    }
    tail_link.next_encoded = nalloc_active_slab_page_encode(bucket_head);
    nalloc_active_slab_link_write(layout, chain->tail, tail_link);
  }
  chain->tail = bucket_tail;
  return true;
}

/* One exact owner-only scan constructs a density-ordered candidate chain.
 * Dense buckets are ordered by increasing free slots, then empty, then sparse
 * buckets by increasing free slots. The table head is published only after all
 * links are complete. */
static bool nalloc_active_slab_partial_index_rebuild(
    nalloc_active_slab_table *table, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id excluded, const nalloc_slab_density_policy *policy) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_record_for(size_class);
  const uint16_t slot_count = nalloc_size_class_slot_count(size_record);
  nalloc_active_slab_partial_buckets buckets = {{0U}, {0U}};

  for (uint8_t entry = 0U; entry < arena->chunk_count; ++entry) {
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    const uint32_t remaining = layout->geometry.page_count - first;
    const uint16_t page_count = remaining < NALLOC_CHUNK_PAGES
                                    ? (uint16_t)remaining
                                    : (uint16_t)NALLOC_CHUNK_PAGES;
    for (uint16_t local = 0U; local < page_count; ++local) {
      const nalloc_page_id page = nalloc_page_id_make(first + local);
      if (nalloc_page_id_equal(page, excluded)) {
        continue;
      }
      uint16_t available = 0U;
      const nalloc_slab_probe_outcome probed = nalloc_slab_local_probe_checked(
          layout, arena->owner, size_class, page, &available);
      if (probed == NALLOC_SLAB_PROBE_INVALID) {
        return false;
      }
      if (probed != NALLOC_SLAB_PROBE_READY) {
        continue;
      }
      const nalloc_slab_density_category category =
          nalloc_slab_density_classify_unchecked(policy, slot_count, available);
      if (category != NALLOC_SLAB_DENSITY_FULL &&
          !nalloc_active_slab_bucket_append(&buckets, layout, page, available,
                                            category)) {
        return false;
      }
    }
  }

  nalloc_active_slab_partial_chain chain = {
      .head = nalloc_page_id_invalid(),
      .tail = nalloc_page_id_invalid(),
  };
  const uint16_t dense_available_max =
      (uint16_t)(slot_count - policy->dense_min_live);
  for (uint16_t available = 1U; available <= dense_available_max; ++available) {
    if (!nalloc_active_slab_chain_append_bucket(layout, &buckets, available,
                                                &chain)) {
      return false;
    }
  }
  if (!nalloc_active_slab_chain_append_bucket(layout, &buckets, slot_count,
                                              &chain)) {
    return false;
  }
  for (uint16_t available = (uint16_t)(dense_available_max + 1U);
       available < slot_count; ++available) {
    if (!nalloc_active_slab_chain_append_bucket(layout, &buckets, available,
                                                &chain)) {
      return false;
    }
  }

  table->partial_hint[size_class.value] = chain.head;
  table->rescan_class_mask &= ~(UINT64_C(1) << size_class.value);
  return true;
}

bool nalloc_active_slab_poll_remote(nalloc_active_slab_table *table,
                                    const nalloc_page_arena *arena,
                                    const nalloc_geometry_layout *layout,
                                    uint16_t page_budget) {
  if (table == NULL || page_budget == 0U ||
      page_budget > NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_CAPACITY ||
      !nalloc_active_slab_table_is_canonical(table, layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout)) {
    return false;
  }
  if (arena->chunk_count == 0U) {
    return true;
  }

  const uint16_t span =
      (uint16_t)((uint16_t)arena->chunk_count * (uint16_t)NALLOC_CHUNK_PAGES);
  uint16_t cursor = nalloc_active_slab_remote_cursor(table);
  if (cursor >= span) {
    cursor = 0U;
  }
  for (uint16_t visited = 0U; visited < page_budget; ++visited) {
    const uint8_t entry = (uint8_t)(cursor >> NALLOC_CHUNK_PAGE_SHIFT);
    const uint16_t local = (uint16_t)(cursor & (NALLOC_CHUNK_PAGES - 1U));
    ++cursor;
    if (cursor == span) {
      cursor = 0U;
    }
    if ((arena->described_chunk_mask & (uint8_t)(UINT8_C(1) << entry)) == 0U) {
      continue;
    }
    const uint32_t first = arena->entries[entry].chunk.value
                           << NALLOC_CHUNK_PAGE_SHIFT;
    if (first + local >= layout->geometry.page_count) {
      continue;
    }
    nalloc_slab_snapshot snapshot;
    const nalloc_slab_probe_outcome outcome = nalloc_slab_snapshot_checked(
        layout, arena->owner, nalloc_page_id_make(first + local), &snapshot);
    if (outcome == NALLOC_SLAB_PROBE_INVALID) {
      return false;
    }
    if (outcome != NALLOC_SLAB_PROBE_READY || snapshot.remote_pending == 0U) {
      continue;
    }
    nalloc_bitmap_drain_result drained;
    if (!nalloc_slab_drain_remote_checked(layout, arena->owner,
                                          snapshot.size_class, snapshot.anchor,
                                          &drained) ||
        drained.overlap_with_local) {
      return false;
    }
    if (drained.returned_count != 0U) {
      nalloc_active_slab_note_return_unchecked(table, snapshot.size_class,
                                               snapshot.anchor,
                                               snapshot.available == 0U);
    }
  }
  nalloc_active_slab_set_remote_cursor(table, cursor);
  return true;
}

static nalloc_slab_result nalloc_active_slab_abort_created(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor) {
  (void)nalloc_slab_retire_empty(arena, layout, size_class, anchor);
  return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
}

static nalloc_slab_result nalloc_active_slab_select(
    nalloc_active_slab_table *table, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id anchor, uintptr_t *address) {
  const nalloc_page_id prior = table->by_class[size_class.value];
  uint16_t prior_cursor = 0U;
  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_active_slab_cursor_for_page(arena, prior, &prior_cursor)) {
    return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
  }
  uintptr_t candidate = 0U;
  if (!nalloc_slab_allocate_local_unchecked(layout, size_class, anchor,
                                            &candidate)) {
    return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
  }
  table->by_class[size_class.value] = anchor;
  if (nalloc_page_id_is_valid(prior)) {
    nalloc_active_slab_set_remote_cursor(table, prior_cursor);
  }
  *address = candidate;
  return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
}

typedef uint8_t nalloc_active_slab_head_outcome;

#define NALLOC_ACTIVE_SLAB_HEAD_READY UINT8_C(0)
#define NALLOC_ACTIVE_SLAB_HEAD_STALE UINT8_C(1)
#define NALLOC_ACTIVE_SLAB_HEAD_INVALID UINT8_C(2)

typedef struct {
  nalloc_page_id anchor;
  nalloc_page_id next;
  nalloc_slab_density_category category;
  bool indexed;
} nalloc_active_slab_head;

static nalloc_active_slab_head_outcome nalloc_active_slab_head_read(
    const nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, nalloc_class_id size_class, uint16_t slot_count,
    const nalloc_slab_density_policy *policy, nalloc_active_slab_head *head) {
  const nalloc_page_id anchor = table->partial_hint[size_class.value];
  uint16_t available = 0U;
  if (!nalloc_page_id_is_valid(anchor) ||
      nalloc_slab_local_probe_checked(layout, owner, size_class, anchor,
                                      &available) != NALLOC_SLAB_PROBE_READY) {
    return NALLOC_ACTIVE_SLAB_HEAD_INVALID;
  }
  const nalloc_slab_density_category category =
      nalloc_slab_density_classify_unchecked(policy, slot_count, available);
  const nalloc_active_slab_partial_link link =
      nalloc_active_slab_link_read(layout, anchor);
  if (nalloc_active_slab_link_is_reset(link)) {
    *head = (nalloc_active_slab_head){
        .anchor = anchor,
        .next = nalloc_page_id_invalid(),
        .category = category,
        .indexed = false,
    };
    return category == NALLOC_SLAB_DENSITY_FULL
               ? NALLOC_ACTIVE_SLAB_HEAD_INVALID
               : NALLOC_ACTIVE_SLAB_HEAD_READY;
  }
  nalloc_page_id next = nalloc_page_id_invalid();
  if (!nalloc_active_slab_link_decode_checked(link, layout, anchor, &next)) {
    return NALLOC_ACTIVE_SLAB_HEAD_INVALID;
  }
  if (link.expected_available != available ||
      link.expected_category != category) {
    return NALLOC_ACTIVE_SLAB_HEAD_STALE;
  }
  *head = (nalloc_active_slab_head){
      .anchor = anchor,
      .next = next,
      .category = category,
      .indexed = true,
  };
  return NALLOC_ACTIVE_SLAB_HEAD_READY;
}

static nalloc_slab_result nalloc_active_slab_select_head(
    nalloc_active_slab_table *table, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_active_slab_head head, uintptr_t *address) {
  const nalloc_slab_result selected = nalloc_active_slab_select(
      table, arena, layout, size_class, head.anchor, address);
  if (selected.outcome == NALLOC_SLAB_OK) {
    table->partial_hint[size_class.value] = head.next;
    if (head.indexed) {
      nalloc_active_slab_link_reset(layout, head.anchor);
    }
  }
  return selected;
}

nalloc_slab_result nalloc_active_slab_allocate_slow(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_slab_density_policy *policy, uintptr_t *address) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_record_checked(size_class);
  if (table == NULL || arena == NULL || address == NULL ||
      size_record == NULL ||
      !nalloc_active_slab_table_is_canonical(table, layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_slab_density_policy_is_canonical(
          policy, nalloc_size_class_slot_count(size_record))) {
    return nalloc_active_slab_result(NALLOC_SLAB_INVALID,
                                     NALLOC_VM_INVALID_ARGUMENT);
  }

  const nalloc_page_id prior = table->by_class[size_class.value];
  const uint64_t class_bit = UINT64_C(1) << size_class.value;
  if (nalloc_page_id_is_valid(prior)) {
    uint16_t available = 0U;
    if (!nalloc_slab_local_available_checked(layout, arena->owner, size_class,
                                             prior, &available)) {
      return nalloc_active_slab_result(NALLOC_SLAB_INVALID, NALLOC_VM_OK);
    }
    if (available != 0U) {
      uintptr_t candidate = 0U;
      if (!nalloc_slab_allocate_local_unchecked(layout, size_class, prior,
                                                &candidate)) {
        return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
      }
      *address = candidate;
      return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
    }
    nalloc_bitmap_drain_result drained;
    if (!nalloc_slab_drain_remote_checked(layout, arena->owner, size_class,
                                          prior, &drained) ||
        drained.overlap_with_local) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
    if (drained.returned_count != 0U) {
      uintptr_t candidate = 0U;
      if (!nalloc_slab_allocate_local_unchecked(layout, size_class, prior,
                                                &candidate)) {
        return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
      }
      *address = candidate;
      return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
    }
  }

  if (!nalloc_active_slab_poll_remote(table, arena, layout,
                                      size_record->slab_pages)) {
    return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
  }
  if (nalloc_page_id_is_valid(prior)) {
    uintptr_t candidate = 0U;
    if (nalloc_slab_allocate_local_unchecked(layout, size_class, prior,
                                             &candidate)) {
      *address = candidate;
      return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
    }
  }

  if ((table->rescan_class_mask & class_bit) != 0U) {
    if (!nalloc_active_slab_partial_index_rebuild(table, arena, layout,
                                                  size_class, prior, policy)) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
  }

  nalloc_active_slab_head head = {
      .anchor = nalloc_page_id_invalid(),
      .next = nalloc_page_id_invalid(),
      .category = NALLOC_SLAB_DENSITY_INVALID,
      .indexed = false,
  };
  if (nalloc_page_id_is_valid(table->partial_hint[size_class.value])) {
    nalloc_active_slab_head_outcome head_outcome = nalloc_active_slab_head_read(
        table, layout, arena->owner, size_class,
        nalloc_size_class_slot_count(size_record), policy, &head);
    if (head_outcome == NALLOC_ACTIVE_SLAB_HEAD_STALE) {
      table->rescan_class_mask |= class_bit;
      if (!nalloc_active_slab_partial_index_rebuild(
              table, arena, layout, size_class, prior, policy)) {
        return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
      }
      if (nalloc_page_id_is_valid(table->partial_hint[size_class.value])) {
        head_outcome = nalloc_active_slab_head_read(
            table, layout, arena->owner, size_class,
            nalloc_size_class_slot_count(size_record), policy, &head);
      } else {
        head_outcome = NALLOC_ACTIVE_SLAB_HEAD_READY;
      }
    }
    if (head_outcome == NALLOC_ACTIVE_SLAB_HEAD_INVALID) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
    if (nalloc_page_id_is_valid(head.anchor) &&
        (head.category == NALLOC_SLAB_DENSITY_DENSE ||
         head.category == NALLOC_SLAB_DENSITY_EMPTY)) {
      return nalloc_active_slab_select_head(table, arena, layout, size_class,
                                            head, address);
    }
    if (nalloc_page_id_is_valid(head.anchor) &&
        head.category != NALLOC_SLAB_DENSITY_SPARSE) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
  }

  nalloc_page_id replacement = nalloc_page_id_invalid();
  const nalloc_slab_result created = nalloc_slab_create(
      arena, layout, backend, size_class, start_entry, &replacement);
  if (created.outcome != NALLOC_SLAB_OK) {
    if (created.outcome == NALLOC_SLAB_NO_CAPACITY &&
        policy->allow_sparse_fallback && nalloc_page_id_is_valid(head.anchor) &&
        head.category == NALLOC_SLAB_DENSITY_SPARSE) {
      return nalloc_active_slab_select_head(table, arena, layout, size_class,
                                            head, address);
    }
    return created;
  }
  uint16_t prior_cursor = 0U;
  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_active_slab_cursor_for_page(arena, prior, &prior_cursor)) {
    return nalloc_active_slab_abort_created(arena, layout, size_class,
                                            replacement);
  }
  uintptr_t candidate = 0U;
  if (!nalloc_slab_allocate_local_unchecked(layout, size_class, replacement,
                                            &candidate)) {
    return nalloc_active_slab_abort_created(arena, layout, size_class,
                                            replacement);
  }
  table->by_class[size_class.value] = replacement;
  if (nalloc_page_id_is_valid(prior)) {
    nalloc_active_slab_set_remote_cursor(table, prior_cursor);
  }
  *address = candidate;
  return created;
}

bool nalloc_active_slab_retire_known_empty(nalloc_active_slab_table *table,
                                           nalloc_page_arena *arena,
                                           const nalloc_geometry_layout *layout,
                                           nalloc_class_id size_class,
                                           nalloc_page_id anchor) {
  if (table == NULL || arena == NULL ||
      nalloc_size_class_record_checked(size_class) == NULL ||
      !nalloc_page_id_is_valid(anchor) ||
      !nalloc_active_slab_table_is_canonical(table, layout)) {
    return false;
  }
  const uint64_t class_bit = UINT64_C(1) << size_class.value;
  const bool had_partial_state =
      nalloc_page_id_is_valid(table->partial_hint[size_class.value]) ||
      (table->rescan_class_mask & class_bit) != 0U;
  if (!nalloc_slab_retire_empty(arena, layout, size_class, anchor)) {
    return false;
  }
  if (nalloc_page_id_equal(table->by_class[size_class.value], anchor)) {
    table->by_class[size_class.value] = nalloc_page_id_invalid();
  }
  /* A retired page may be the head or an interior link. Discarding the cold
   * advisory chain before another selection prevents stale IDs from becoming
   * reachable; the next refill rebuilds it exactly when peers may remain. */
  table->partial_hint[size_class.value] = nalloc_page_id_invalid();
  if (had_partial_state) {
    table->rescan_class_mask |= class_bit;
  } else {
    table->rescan_class_mask &= ~class_bit;
  }
  return true;
}

bool nalloc_active_slab_retire_empty(nalloc_active_slab_table *table,
                                     nalloc_page_arena *arena,
                                     const nalloc_geometry_layout *layout,
                                     nalloc_class_id size_class) {
  if (table == NULL || size_class.value >= NALLOC_SIZE_CLASS_COUNT) {
    return false;
  }
  return nalloc_active_slab_retire_known_empty(
      table, arena, layout, size_class, table->by_class[size_class.value]);
}
