#include "nalloc/internal/active_slab.h"

#include <string.h>

/* Owner-only candidate links occupy bytes already reserved in each external
 * local slab record. Zero is the canonical unlinked representation; valid page
 * IDs are encoded as ID + 1 so page zero remains representable. */
typedef struct {
  uint32_t next_encoded;
} nalloc_active_slab_candidate_link;

_Static_assert(sizeof(nalloc_active_slab_candidate_link) == 4U,
               "candidate links remain compact");
_Static_assert(sizeof(((nalloc_local_bitmap *)0)->padding) >=
                   sizeof(nalloc_active_slab_candidate_link),
               "candidate links fit existing local-record padding");

static uint32_t nalloc_active_slab_page_encode(nalloc_page_id page) {
  return nalloc_page_id_is_valid(page) ? page.value + UINT32_C(1) : UINT32_C(0);
}

static nalloc_page_id nalloc_active_slab_page_decode(uint32_t encoded) {
  return encoded == 0U ? nalloc_page_id_invalid()
                       : nalloc_page_id_make(encoded - UINT32_C(1));
}

static nalloc_active_slab_candidate_link
nalloc_active_slab_link_read(const nalloc_geometry_layout *layout,
                             nalloc_page_id anchor) {
  nalloc_active_slab_candidate_link link;
  memcpy(&link, nalloc_slab_local_record_unchecked(layout, anchor)->padding,
         sizeof(link));
  return link;
}

static void
nalloc_active_slab_link_write(const nalloc_geometry_layout *layout,
                              nalloc_page_id anchor,
                              nalloc_active_slab_candidate_link link) {
  memcpy(nalloc_slab_local_record_unchecked(layout, anchor)->padding, &link,
         sizeof(link));
}

static void nalloc_active_slab_link_reset(const nalloc_geometry_layout *layout,
                                          nalloc_page_id anchor) {
  nalloc_active_slab_link_write(layout, anchor,
                                (nalloc_active_slab_candidate_link){0});
}

static bool
nalloc_active_slab_link_is_reset(nalloc_active_slab_candidate_link link) {
  return link.next_encoded == 0U;
}

static bool
nalloc_active_slab_link_decode_checked(nalloc_active_slab_candidate_link link,
                                       const nalloc_geometry_layout *layout,
                                       nalloc_page_id anchor,
                                       nalloc_page_id *next) {
  const nalloc_page_id candidate =
      nalloc_active_slab_page_decode(link.next_encoded);
  if (nalloc_page_id_is_valid(candidate) &&
      (candidate.value >= layout->geometry.page_count ||
       nalloc_page_id_equal(candidate, anchor))) {
    return false;
  }
  *next = candidate;
  return true;
}

void nalloc_active_slab_note_transition_unchecked(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor) {
  const uint64_t class_bit = UINT64_C(1) << size_class.value;
  const nalloc_page_id prior = table->candidate_head[size_class.value];
  if ((table->policy_word & class_bit) != 0U &&
      !nalloc_page_id_is_valid(prior)) {
    return;
  }
  if (nalloc_page_id_equal(prior, anchor) ||
      !nalloc_active_slab_link_is_reset(
          nalloc_active_slab_link_read(layout, anchor))) {
    table->candidate_head[size_class.value] = nalloc_page_id_invalid();
    table->policy_word |= class_bit;
    return;
  }
  nalloc_active_slab_link_write(
      layout, anchor,
      (nalloc_active_slab_candidate_link){
          .next_encoded = nalloc_active_slab_page_encode(prior),
      });
  table->candidate_head[size_class.value] = anchor;
  if (nalloc_page_id_is_valid(prior)) {
    table->policy_word |= class_bit;
  }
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
  for (size_t index = 0U; index < NALLOC_ACTIVE_SLAB_SLOT_COUNT; ++index) {
    table->by_class[index] = nalloc_active_ref_exhausted();
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    table->candidate_head[index] = nalloc_page_id_invalid();
  }
  table->reserved = 0U;
  table->policy_word = UINT64_C(0);
  return true;
}

bool nalloc_active_slab_table_is_canonical(
    const nalloc_active_slab_table *table,
    const nalloc_geometry_layout *layout) {
  if (table == NULL || layout == NULL || layout->geometry.page_count == 0U) {
    return false;
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    const nalloc_active_ref active = table->by_class[index];
    const nalloc_page_id anchor =
        nalloc_active_ref_is_exhausted(active)
            ? nalloc_page_id_invalid()
            : nalloc_active_ref_page_unchecked(active);
    const nalloc_page_id candidate = table->candidate_head[index];
    if ((nalloc_page_id_is_valid(anchor) &&
         anchor.value >= layout->geometry.page_count) ||
        (nalloc_page_id_is_valid(candidate) &&
         candidate.value >= layout->geometry.page_count) ||
        (nalloc_page_id_is_valid(anchor) &&
         nalloc_page_id_equal(anchor, candidate))) {
      return false;
    }
  }
  return nalloc_active_ref_is_exhausted(
             table->by_class[NALLOC_ACTIVE_SLAB_SENTINEL_CLASS]) &&
         table->reserved == 0U &&
         (table->policy_word & ~NALLOC_ACTIVE_SLAB_POLICY_MASK) == 0U;
}

static void
nalloc_active_slab_set_remote_cursor(nalloc_active_slab_table *table,
                                     uint16_t cursor) {
  table->policy_word =
      (table->policy_word & ~NALLOC_ACTIVE_SLAB_REMOTE_CURSOR_MASK) |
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
  nalloc_active_slab_note_return_unchecked(table, layout, returned.size_class,
                                           returned.anchor, returned.was_full);
  return true;
}

typedef struct {
  uint32_t head_encoded[NALLOC_BITMAP_MAX_SLOTS + 1U];
  uint32_t tail_encoded[NALLOC_BITMAP_MAX_SLOTS + 1U];
} nalloc_active_slab_candidate_buckets;

typedef struct {
  nalloc_page_id head;
  nalloc_page_id tail;
} nalloc_active_slab_candidate_chain;

_Static_assert(sizeof(nalloc_active_slab_candidate_buckets) == 2056U,
               "reorder buckets have a fixed cold-stack budget");
_Static_assert(sizeof(nalloc_active_slab_candidate_chain) == 8U,
               "candidate chain uses two compact IDs");

static void
nalloc_active_slab_bucket_append(nalloc_active_slab_candidate_buckets *buckets,
                                 const nalloc_geometry_layout *layout,
                                 nalloc_page_id anchor, uint16_t available) {
  const nalloc_active_slab_candidate_link link = {
      .next_encoded = 0U,
  };
  nalloc_active_slab_link_write(layout, anchor, link);
  const uint32_t encoded = nalloc_active_slab_page_encode(anchor);
  if (buckets->head_encoded[available] == 0U) {
    buckets->head_encoded[available] = encoded;
  } else {
    const nalloc_page_id tail =
        nalloc_active_slab_page_decode(buckets->tail_encoded[available]);
    nalloc_active_slab_candidate_link tail_link =
        nalloc_active_slab_link_read(layout, tail);
    tail_link.next_encoded = encoded;
    nalloc_active_slab_link_write(layout, tail, tail_link);
  }
  buckets->tail_encoded[available] = encoded;
}

static void nalloc_active_slab_chain_append_bucket(
    const nalloc_geometry_layout *layout,
    const nalloc_active_slab_candidate_buckets *buckets, uint16_t available,
    nalloc_active_slab_candidate_chain *chain) {
  const nalloc_page_id bucket_head =
      nalloc_active_slab_page_decode(buckets->head_encoded[available]);
  if (!nalloc_page_id_is_valid(bucket_head)) {
    return;
  }
  const nalloc_page_id bucket_tail =
      nalloc_active_slab_page_decode(buckets->tail_encoded[available]);
  if (!nalloc_page_id_is_valid(chain->head)) {
    chain->head = bucket_head;
  } else {
    nalloc_active_slab_candidate_link tail_link =
        nalloc_active_slab_link_read(layout, chain->tail);
    tail_link.next_encoded = nalloc_active_slab_page_encode(bucket_head);
    nalloc_active_slab_link_write(layout, chain->tail, tail_link);
  }
  chain->tail = bucket_tail;
}

/* Publish buckets in density order: dense by increasing availability, then
 * empty, then sparse by increasing availability. */
static void nalloc_active_slab_candidate_chain_publish(
    nalloc_active_slab_table *table, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, const nalloc_slab_density_policy *policy,
    const nalloc_active_slab_candidate_buckets *buckets) {
  const uint16_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  nalloc_active_slab_candidate_chain chain = {
      .head = nalloc_page_id_invalid(),
      .tail = nalloc_page_id_invalid(),
  };
  const uint16_t dense_available_max =
      (uint16_t)(slot_count - policy->dense_min_live);
  for (uint16_t available = 1U; available <= dense_available_max; ++available) {
    nalloc_active_slab_chain_append_bucket(layout, buckets, available, &chain);
  }
  nalloc_active_slab_chain_append_bucket(layout, buckets, slot_count, &chain);
  for (uint16_t available = (uint16_t)(dense_available_max + 1U);
       available < slot_count; ++available) {
    nalloc_active_slab_chain_append_bucket(layout, buckets, available, &chain);
  }

  table->candidate_head[size_class.value] = chain.head;
  table->policy_word &= ~(UINT64_C(1) << size_class.value);
}

/* Local returns preserve a complete candidate chain. Validate its bounded
 * topology before rewriting links, then inspect only those candidates to
 * restore density order. */
static bool nalloc_active_slab_candidate_chain_reorder(
    nalloc_active_slab_table *table, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id excluded, const nalloc_slab_density_policy *policy) {
  const uint16_t candidate_limit =
      (uint16_t)((uint16_t)arena->chunk_count * (uint16_t)NALLOC_CHUNK_PAGES);
  const uint16_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  const uint8_t word_count = nalloc_bitmap_word_count(slot_count);
  nalloc_page_id cursor = table->candidate_head[size_class.value];
  uint16_t candidate_count = 0U;
  while (nalloc_page_id_is_valid(cursor) && candidate_count < candidate_limit) {
    uint16_t ignored_cursor = 0U;
    if (nalloc_page_id_equal(cursor, excluded) ||
        !nalloc_active_slab_cursor_for_page(arena, cursor, &ignored_cursor)) {
      return false;
    }
    nalloc_page_id next = nalloc_page_id_invalid();
    if (!nalloc_active_slab_link_decode_checked(
            nalloc_active_slab_link_read(layout, cursor), layout, cursor,
            &next)) {
      return false;
    }
    const nalloc_local_bitmap *const local =
        nalloc_slab_local_record_unchecked(layout, cursor);
    if (local->slot_count != slot_count || local->word_count != word_count) {
      return false;
    }
    const uint16_t available = nalloc_local_bitmap_available_unchecked(local);
    if (available == 0U || available > slot_count) {
      return false;
    }
    cursor = next;
    ++candidate_count;
  }
  if (nalloc_page_id_is_valid(cursor)) {
    return false;
  }

  nalloc_active_slab_candidate_buckets buckets = {{0U}, {0U}};
  cursor = table->candidate_head[size_class.value];
  for (uint16_t index = 0U; index < candidate_count; ++index) {
    const nalloc_active_slab_candidate_link old_link =
        nalloc_active_slab_link_read(layout, cursor);
    const nalloc_page_id next =
        nalloc_active_slab_page_decode(old_link.next_encoded);
    const nalloc_local_bitmap *const local =
        nalloc_slab_local_record_unchecked(layout, cursor);
    const uint16_t available = nalloc_local_bitmap_available_unchecked(local);
    nalloc_active_slab_bucket_append(&buckets, layout, cursor, available);
    cursor = next;
  }
  nalloc_active_slab_candidate_chain_publish(table, layout, size_class, policy,
                                             &buckets);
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
      nalloc_active_slab_note_return_unchecked(
          table, layout, snapshot.size_class, snapshot.anchor,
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
  const nalloc_page_id prior =
      nalloc_active_slab_page_unchecked(table, size_class);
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
  nalloc_active_slab_publish_unchecked(table, size_class, anchor);
  if (nalloc_page_id_is_valid(prior)) {
    nalloc_active_slab_set_remote_cursor(table, prior_cursor);
  }
  *address = candidate;
  return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
}

typedef uint8_t nalloc_active_slab_head_outcome;

#define NALLOC_ACTIVE_SLAB_HEAD_READY UINT8_C(0)
#define NALLOC_ACTIVE_SLAB_HEAD_INVALID UINT8_C(1)

typedef struct {
  nalloc_page_id anchor;
  nalloc_page_id next;
  nalloc_slab_density_category category;
} nalloc_active_slab_head;

static nalloc_active_slab_head_outcome nalloc_active_slab_head_read(
    const nalloc_active_slab_table *table, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    uint16_t slot_count, const nalloc_slab_density_policy *policy,
    nalloc_active_slab_head *head) {
  const nalloc_page_id anchor = table->candidate_head[size_class.value];
  uint16_t ignored_cursor = 0U;
  if (!nalloc_page_id_is_valid(anchor) ||
      !nalloc_active_slab_cursor_for_page(arena, anchor, &ignored_cursor)) {
    return NALLOC_ACTIVE_SLAB_HEAD_INVALID;
  }
  const nalloc_local_bitmap *const local =
      nalloc_slab_local_record_unchecked(layout, anchor);
  if (local->slot_count != slot_count ||
      local->word_count != nalloc_bitmap_word_count(slot_count)) {
    return NALLOC_ACTIVE_SLAB_HEAD_INVALID;
  }
  const uint16_t available = nalloc_local_bitmap_available_unchecked(local);
  if (available == 0U || available > slot_count) {
    return NALLOC_ACTIVE_SLAB_HEAD_INVALID;
  }
  const nalloc_slab_density_category category =
      nalloc_slab_density_classify_unchecked(policy, slot_count, available);
  const nalloc_active_slab_candidate_link link =
      nalloc_active_slab_link_read(layout, anchor);
  nalloc_page_id next = nalloc_page_id_invalid();
  if (!nalloc_active_slab_link_decode_checked(link, layout, anchor, &next)) {
    return NALLOC_ACTIVE_SLAB_HEAD_INVALID;
  }
  *head = (nalloc_active_slab_head){
      .anchor = anchor,
      .next = next,
      .category = category,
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
    table->candidate_head[size_class.value] = head.next;
    nalloc_active_slab_link_reset(layout, head.anchor);
  }
  return selected;
}

static nalloc_slab_result nalloc_active_slab_try_candidate(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    const nalloc_size_class_record *size_record,
    const nalloc_slab_density_policy *policy, nalloc_page_id excluded,
    nalloc_active_slab_head *head, uintptr_t *address) {
  const uint64_t class_bit = UINT64_C(1) << size_class.value;
  if ((table->policy_word & class_bit) != 0U) {
    if (!nalloc_page_id_is_valid(table->candidate_head[size_class.value]) ||
        !nalloc_active_slab_candidate_chain_reorder(
            table, arena, layout, size_class, excluded, policy)) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
  }
  *head = (nalloc_active_slab_head){
      .anchor = nalloc_page_id_invalid(),
      .next = nalloc_page_id_invalid(),
      .category = NALLOC_SLAB_DENSITY_INVALID,
  };
  if (nalloc_page_id_is_valid(table->candidate_head[size_class.value])) {
    const nalloc_active_slab_head_outcome head_outcome =
        nalloc_active_slab_head_read(table, arena, layout, size_class,
                                     nalloc_size_class_slot_count(size_record),
                                     policy, head);
    if (head_outcome == NALLOC_ACTIVE_SLAB_HEAD_INVALID) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
    if (nalloc_page_id_is_valid(head->anchor) &&
        (head->category == NALLOC_SLAB_DENSITY_DENSE ||
         head->category == NALLOC_SLAB_DENSITY_EMPTY)) {
      return nalloc_active_slab_select_head(table, arena, layout, size_class,
                                            *head, address);
    }
    if (nalloc_page_id_is_valid(head->anchor) &&
        head->category != NALLOC_SLAB_DENSITY_SPARSE) {
      return nalloc_active_slab_result(NALLOC_SLAB_QUARANTINED, NALLOC_VM_OK);
    }
  }
  return nalloc_active_slab_result(NALLOC_SLAB_SKIPPED, NALLOC_VM_OK);
}

static nalloc_slab_result nalloc_active_slab_allocate_refill(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_size_class_record *size_record,
    const nalloc_slab_density_policy *policy, uintptr_t *address) {
  const nalloc_page_id prior =
      nalloc_active_slab_page_unchecked(table, size_class);
  if (nalloc_page_id_is_valid(prior)) {
    uintptr_t candidate = 0U;
    if (nalloc_slab_allocate_local_unchecked(layout, size_class, prior,
                                             &candidate)) {
      *address = candidate;
      return nalloc_active_slab_result(NALLOC_SLAB_OK, NALLOC_VM_OK);
    }
  }

  nalloc_active_slab_head head;
  nalloc_slab_result selected = nalloc_active_slab_try_candidate(
      table, arena, layout, size_class, size_record, policy, prior, &head,
      address);
  if (selected.outcome != NALLOC_SLAB_SKIPPED) {
    return selected;
  }

  if (nalloc_page_id_is_valid(prior)) {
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
  selected = nalloc_active_slab_try_candidate(table, arena, layout, size_class,
                                              size_record, policy, prior, &head,
                                              address);
  if (selected.outcome != NALLOC_SLAB_SKIPPED) {
    return selected;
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
  nalloc_active_slab_publish_unchecked(table, size_class, replacement);
  if (nalloc_page_id_is_valid(prior)) {
    nalloc_active_slab_set_remote_cursor(table, prior_cursor);
  }
  *address = candidate;
  return created;
}

nalloc_slab_result nalloc_active_slab_allocate_refill_unchecked(
    nalloc_active_slab_table *table, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_slab_density_policy *policy, uintptr_t *address) {
  return nalloc_active_slab_allocate_refill(
      table, arena, layout, backend, size_class, start_entry,
      nalloc_size_class_record_for(size_class), policy, address);
}

typedef struct {
  nalloc_page_id prior;
  nalloc_page_id next;
  bool linked;
} nalloc_active_slab_unlink;

static bool nalloc_active_slab_find_unlink(
    const nalloc_active_slab_table *table, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id target, nalloc_active_slab_unlink *unlink) {
  const uint16_t candidate_limit =
      (uint16_t)((uint16_t)arena->chunk_count * (uint16_t)NALLOC_CHUNK_PAGES);
  nalloc_page_id prior = nalloc_page_id_invalid();
  nalloc_page_id cursor = table->candidate_head[size_class.value];
  for (uint16_t visited = 0U;
       nalloc_page_id_is_valid(cursor) && visited < candidate_limit;
       ++visited) {
    uint16_t ignored_cursor = 0U;
    if (!nalloc_active_slab_cursor_for_page(arena, cursor, &ignored_cursor)) {
      return false;
    }
    nalloc_page_id next = nalloc_page_id_invalid();
    if (!nalloc_active_slab_link_decode_checked(
            nalloc_active_slab_link_read(layout, cursor), layout, cursor,
            &next)) {
      return false;
    }
    if (nalloc_page_id_equal(cursor, target)) {
      *unlink = (nalloc_active_slab_unlink){
          .prior = prior,
          .next = next,
          .linked = true,
      };
      return true;
    }
    prior = cursor;
    cursor = next;
  }
  if (nalloc_page_id_is_valid(cursor)) {
    return false;
  }
  *unlink = (nalloc_active_slab_unlink){
      .prior = nalloc_page_id_invalid(),
      .next = nalloc_page_id_invalid(),
      .linked = false,
  };
  return true;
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
  nalloc_active_slab_unlink unlink;
  if (!nalloc_active_slab_find_unlink(table, arena, layout, size_class, anchor,
                                      &unlink)) {
    return false;
  }
  if (!nalloc_slab_retire_empty(arena, layout, size_class, anchor)) {
    return false;
  }
  if (nalloc_active_ref_matches_page(table->by_class[size_class.value],
                                     anchor)) {
    table->by_class[size_class.value] = nalloc_active_ref_exhausted();
  }
  if (unlink.linked) {
    if (nalloc_page_id_is_valid(unlink.prior)) {
      nalloc_active_slab_link_write(
          layout, unlink.prior,
          (nalloc_active_slab_candidate_link){
              .next_encoded = nalloc_active_slab_page_encode(unlink.next),
          });
    } else {
      table->candidate_head[size_class.value] = unlink.next;
    }
    nalloc_active_slab_link_reset(layout, anchor);
  }
  if (!nalloc_page_id_is_valid(table->candidate_head[size_class.value])) {
    table->policy_word &= ~class_bit;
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
      table, arena, layout, size_class,
      nalloc_active_slab_page_unchecked(table, size_class));
}
