#include "nalloc/internal/small_slabs.h"

#include <string.h>

/* Owner-only reuse links occupy bytes already reserved in each external
 * local slab record. Zero is the canonical unlinked representation; valid page
 * IDs are encoded as ID + 1 so page zero remains representable. */
typedef struct {
  uint32_t next_encoded;
} nalloc_small_slabs_reuse_link;

_Static_assert(sizeof(nalloc_small_slabs_reuse_link) == 4U,
               "reuse links remain compact");
_Static_assert(sizeof(((nalloc_local_bitmap *)0)->padding) >=
                   sizeof(nalloc_small_slabs_reuse_link),
               "reuse links fit existing local-record padding");

static uint32_t nalloc_small_slabs_page_encode(nalloc_page_id page) {
  return nalloc_page_id_is_valid(page) ? page.value + UINT32_C(1) : UINT32_C(0);
}

static nalloc_page_id nalloc_small_slabs_page_decode(uint32_t encoded) {
  return encoded == 0U ? nalloc_page_id_invalid()
                       : nalloc_page_id_make(encoded - UINT32_C(1));
}

static nalloc_small_slabs_reuse_link
nalloc_small_slabs_link_read(const nalloc_geometry_layout *layout,
                             nalloc_page_id anchor) {
  nalloc_small_slabs_reuse_link link;
  memcpy(&link, nalloc_small_slab_local_record(layout, anchor)->padding,
         sizeof(link));
  return link;
}

static void nalloc_small_slabs_link_write(const nalloc_geometry_layout *layout,
                                          nalloc_page_id anchor,
                                          nalloc_small_slabs_reuse_link link) {
  memcpy(nalloc_small_slab_local_record(layout, anchor)->padding, &link,
         sizeof(link));
}

static bool
nalloc_small_slabs_try_link_decode(nalloc_small_slabs_reuse_link link,
                                   const nalloc_geometry_layout *layout,
                                   nalloc_page_id *next) {
  const nalloc_page_id decoded =
      nalloc_small_slabs_page_decode(link.next_encoded);
  if (nalloc_page_id_is_valid(decoded) &&
      decoded.value >= layout->geometry.page_count) {
    return false;
  }
  *next = decoded;
  return true;
}

static NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_slabs_page_is_bounded(const nalloc_geometry_layout *layout,
                                   nalloc_page_id page, uint16_t *cursor) {
  if (layout == NULL || cursor == NULL || !nalloc_page_id_is_valid(page) ||
      page.value >= layout->geometry.page_count) {
    return false;
  }
  *cursor = nalloc_geometry_page_in_chunk(page).value;
  return true;
}

static nalloc_page_id
nalloc_small_slabs_poll_read(const nalloc_geometry_layout *layout,
                             nalloc_page_id slab) {
  return nalloc_small_slabs_page_decode(
      nalloc_small_slabs_link_read(layout, slab).next_encoded);
}

static void nalloc_small_slabs_poll_write(const nalloc_geometry_layout *layout,
                                          nalloc_page_id slab,
                                          nalloc_page_id poll) {
  nalloc_small_slabs_link_write(
      layout, slab,
      (nalloc_small_slabs_reuse_link){
          .next_encoded = nalloc_small_slabs_page_encode(poll),
      });
}

static bool nalloc_small_slabs_reuse_queue_can_append(
    const nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor) {
  const nalloc_page_id tail = slabs->reuse_tail[size_class.value];
  const nalloc_page_id poll = nalloc_small_slabs_poll_read(layout, anchor);
  if (!nalloc_page_id_is_valid(tail)) {
    return !nalloc_page_id_is_valid(poll);
  }
  nalloc_page_id first = nalloc_page_id_invalid();
  return nalloc_page_id_is_valid(poll) &&
         poll.value < layout->geometry.page_count &&
         nalloc_small_slabs_try_link_decode(
             nalloc_small_slabs_link_read(layout, tail), layout, &first) &&
         nalloc_page_id_is_valid(first) &&
         !nalloc_page_id_equal(anchor, tail) &&
         !nalloc_page_id_equal(anchor, first) &&
         !nalloc_page_id_equal(anchor, poll);
}

/* reuse_queue_can_append established the remote poll page and circular tail.
 * Returns the poll page that the replacement slab must carry. */
static nalloc_page_id nalloc_small_slabs_reuse_queue_append(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, nalloc_page_id poll) {
  const nalloc_page_id tail = slabs->reuse_tail[size_class.value];
  const bool empty = !nalloc_page_id_is_valid(tail);
  const nalloc_page_id first =
      empty ? anchor
            : nalloc_small_slabs_page_decode(
                  nalloc_small_slabs_link_read(layout, tail).next_encoded);
  nalloc_small_slabs_link_write(
      layout, anchor,
      (nalloc_small_slabs_reuse_link){
          .next_encoded = nalloc_small_slabs_page_encode(first),
      });
  if (!empty) {
    nalloc_small_slabs_link_write(
        layout, tail,
        (nalloc_small_slabs_reuse_link){
            .next_encoded = nalloc_small_slabs_page_encode(anchor),
        });
  }
  slabs->reuse_tail[size_class.value] = anchor;
  if (empty) {
    poll = anchor;
  }
  return poll;
}

bool nalloc_small_slabs_initialize(nalloc_small_slabs *slabs) {
  if (slabs == NULL) {
    return false;
  }
  for (size_t index = 0U; index < NALLOC_SMALL_SLABS_SLOT_COUNT; ++index) {
    slabs->slab[index] = nalloc_slab_ref_exhausted();
  }
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    slabs->reuse_tail[index] = nalloc_page_id_invalid();
  }
  slabs->shared_slab_count = 0U;
  slabs->policy_word = UINT64_C(0);
  return true;
}

bool nalloc_small_slabs_is_canonical(const nalloc_small_slabs *slabs,
                                     const nalloc_geometry_layout *layout) {
  if (slabs == NULL || layout == NULL || layout->geometry.page_count == 0U) {
    return false;
  }
  bool has_slab = false;
  for (uint8_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    const nalloc_slab_ref slab = slabs->slab[index];
    const nalloc_page_id anchor = nalloc_slab_ref_is_exhausted(slab)
                                      ? nalloc_page_id_invalid()
                                      : nalloc_slab_ref_page(slab);
    const nalloc_page_id tail = slabs->reuse_tail[index];
    if ((nalloc_page_id_is_valid(anchor) &&
         anchor.value >= layout->geometry.page_count) ||
        (nalloc_page_id_is_valid(tail) &&
         (tail.value >= layout->geometry.page_count ||
          !nalloc_page_id_is_valid(anchor) ||
          nalloc_page_id_equal(anchor, tail)))) {
      return false;
    }
    has_slab = has_slab || nalloc_page_id_is_valid(anchor) ||
               nalloc_page_id_is_valid(tail);
  }
  return nalloc_slab_ref_is_exhausted(
             slabs->slab[NALLOC_SMALL_SLABS_SENTINEL_CLASS]) &&
         slabs->shared_slab_count <= layout->geometry.page_count &&
         (slabs->shared_slab_count == 0U || has_slab) &&
         (slabs->policy_word & ~NALLOC_SMALL_SLABS_POLICY_MASK) == 0U;
}

bool nalloc_small_slabs_try_return_local(nalloc_small_slabs *slabs,
                                         const nalloc_geometry_layout *layout,
                                         nalloc_owner_token owner,
                                         uintptr_t address) {
  if (!nalloc_small_slabs_is_canonical(slabs, layout)) {
    return false;
  }
  nalloc_small_slab_local_return returned;
  if (!nalloc_small_slab_try_return_local_routed(layout, owner, address,
                                                 &returned)) {
    return false;
  }
  nalloc_small_slabs_note_return(slabs, returned.size_class, returned.anchor);
  return true;
}

typedef struct {
  uint32_t head_encoded[NALLOC_BITMAP_MAX_SLOTS + 1U];
  uint32_t tail_encoded[NALLOC_BITMAP_MAX_SLOTS + 1U];
} nalloc_small_slabs_reuse_buckets;

typedef struct {
  nalloc_page_id head;
  nalloc_page_id tail;
} nalloc_small_slabs_reuse_queue;

_Static_assert(sizeof(nalloc_small_slabs_reuse_buckets) == 2056U,
               "reorder buckets have a fixed cold-stack budget");
_Static_assert(sizeof(nalloc_small_slabs_reuse_queue) == 8U,
               "reuse reorder uses two compact IDs");

static void
nalloc_small_slabs_bucket_append(nalloc_small_slabs_reuse_buckets *buckets,
                                 const nalloc_geometry_layout *layout,
                                 nalloc_page_id anchor, uint16_t available) {
  const nalloc_small_slabs_reuse_link link = {
      .next_encoded = 0U,
  };
  nalloc_small_slabs_link_write(layout, anchor, link);
  const uint32_t encoded = nalloc_small_slabs_page_encode(anchor);
  if (buckets->head_encoded[available] == 0U) {
    buckets->head_encoded[available] = encoded;
  } else {
    const nalloc_page_id tail =
        nalloc_small_slabs_page_decode(buckets->tail_encoded[available]);
    nalloc_small_slabs_reuse_link tail_link =
        nalloc_small_slabs_link_read(layout, tail);
    tail_link.next_encoded = encoded;
    nalloc_small_slabs_link_write(layout, tail, tail_link);
  }
  buckets->tail_encoded[available] = encoded;
}

static void nalloc_small_slabs_chain_append_bucket(
    const nalloc_geometry_layout *layout,
    const nalloc_small_slabs_reuse_buckets *buckets, uint16_t available,
    nalloc_small_slabs_reuse_queue *chain) {
  const nalloc_page_id bucket_head =
      nalloc_small_slabs_page_decode(buckets->head_encoded[available]);
  if (!nalloc_page_id_is_valid(bucket_head)) {
    return;
  }
  const nalloc_page_id bucket_tail =
      nalloc_small_slabs_page_decode(buckets->tail_encoded[available]);
  if (!nalloc_page_id_is_valid(chain->head)) {
    chain->head = bucket_head;
  } else {
    nalloc_small_slabs_reuse_link tail_link =
        nalloc_small_slabs_link_read(layout, chain->tail);
    tail_link.next_encoded = nalloc_small_slabs_page_encode(bucket_head);
    nalloc_small_slabs_link_write(layout, chain->tail, tail_link);
  }
  chain->tail = bucket_tail;
}

/* Publish a circular queue in density order: dense by increasing availability,
 * then empty, sparse by increasing availability, and finally full. */
static void nalloc_small_slabs_reuse_queue_publish(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, const nalloc_small_slab_density_policy *policy,
    const nalloc_small_slabs_reuse_buckets *buckets) {
  const uint16_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  nalloc_small_slabs_reuse_queue chain = {
      .head = nalloc_page_id_invalid(),
      .tail = nalloc_page_id_invalid(),
  };
  const uint16_t dense_available_max =
      (uint16_t)(slot_count - policy->dense_min_live);
  for (uint16_t available = 1U; available <= dense_available_max; ++available) {
    nalloc_small_slabs_chain_append_bucket(layout, buckets, available, &chain);
  }
  nalloc_small_slabs_chain_append_bucket(layout, buckets, slot_count, &chain);
  for (uint16_t available = (uint16_t)(dense_available_max + 1U);
       available < slot_count; ++available) {
    nalloc_small_slabs_chain_append_bucket(layout, buckets, available, &chain);
  }
  nalloc_small_slabs_chain_append_bucket(layout, buckets, 0U, &chain);

  nalloc_small_slabs_link_write(
      layout, chain.tail,
      (nalloc_small_slabs_reuse_link){
          .next_encoded = nalloc_small_slabs_page_encode(chain.head),
      });
  slabs->reuse_tail[size_class.value] = chain.tail;
  slabs->policy_word &= ~(UINT64_C(1) << size_class.value);
}

/* Local returns change occupancy but never queue topology. The owner consumes
 * the bounded queue it published and rewrites only its external links. The
 * diagnostic allocation adapter validates topology before entering here. */
static bool nalloc_small_slabs_reuse_queue_reorder(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class,
    const nalloc_small_slab_density_policy *policy) {
  const uint16_t reuse_limit = NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY;
  const uint16_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  const nalloc_page_id tail = slabs->reuse_tail[size_class.value];
  const nalloc_page_id first = nalloc_small_slabs_page_decode(
      nalloc_small_slabs_link_read(layout, tail).next_encoded);
  nalloc_page_id cursor = first;
  uint16_t reuse_count = 0U;
  uint16_t common_available = UINT16_MAX;
  bool closed = false;
  bool uniform = true;
  while (reuse_count < reuse_limit) {
    nalloc_local_bitmap *const local =
        nalloc_small_slab_local_record(layout, cursor);
    const uint16_t available = nalloc_local_bitmap_available(local);
    if (available == slot_count && slot_count <= NALLOC_BITMAP_WORD_BITS) {
      nalloc_local_bitmap_set_all_available_contiguous(local);
    }
    if (common_available == UINT16_MAX) {
      common_available = available;
    } else {
      uniform = uniform && available == common_available;
    }
    ++reuse_count;
    if (nalloc_page_id_equal(cursor, tail)) {
      closed = true;
      break;
    }
    cursor = nalloc_small_slabs_page_decode(
        nalloc_small_slabs_link_read(layout, cursor).next_encoded);
  }
  if (!closed) {
    return false;
  }
  if (uniform) {
    slabs->policy_word &= ~(UINT64_C(1) << size_class.value);
    return true;
  }

  nalloc_small_slabs_reuse_buckets buckets;
  const size_t bucket_bytes =
      ((size_t)slot_count + (size_t)UINT8_C(1)) * sizeof(uint32_t);
  memset(buckets.head_encoded, 0, bucket_bytes);
  memset(buckets.tail_encoded, 0, bucket_bytes);
  cursor = first;
  for (uint16_t index = 0U; index < reuse_count; ++index) {
    const nalloc_small_slabs_reuse_link old_link =
        nalloc_small_slabs_link_read(layout, cursor);
    const nalloc_page_id next =
        nalloc_small_slabs_page_decode(old_link.next_encoded);
    const nalloc_local_bitmap *const local =
        nalloc_small_slab_local_record(layout, cursor);
    const uint16_t available = nalloc_local_bitmap_available(local);
    nalloc_small_slabs_bucket_append(&buckets, layout, cursor, available);
    cursor = next;
  }
  nalloc_small_slabs_reuse_queue_publish(slabs, layout, size_class, policy,
                                         &buckets);
  return true;
}

bool nalloc_small_slabs_poll_remote(nalloc_small_slabs *slabs,
                                    const nalloc_page_arena *arena,
                                    const nalloc_geometry_layout *layout,
                                    nalloc_class_id size_class,
                                    uint16_t page_budget) {
  const nalloc_size_class_record *const record =
      nalloc_size_class_try_record(size_class);
  if (slabs == NULL || arena == NULL || layout == NULL || record == NULL ||
      layout->geometry.page_count == 0U ||
      arena->chunk_count > NALLOC_PAGE_ARENA_CHUNK_CAPACITY ||
      page_budget == 0U ||
      page_budget > NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY ||
      !nalloc_owner_token_is_valid(arena->owner)) {
    return false;
  }
  if (nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class)) {
    return true;
  }

  const nalloc_page_id slab = nalloc_small_slabs_page(slabs, size_class);
  uint16_t ignored_slab_cursor = 0U;
  if (!nalloc_page_id_is_valid(slab) ||
      !nalloc_small_slabs_page_is_bounded(layout, slab, &ignored_slab_cursor)) {
    return false;
  }
  nalloc_page_id cycle_start = nalloc_page_id_invalid();
  for (uint16_t advanced = 0U; advanced < page_budget;) {
    const nalloc_page_id queued = nalloc_small_slabs_poll_read(layout, slab);
    if (!nalloc_page_id_is_valid(queued) ||
        queued.value >= layout->geometry.page_count ||
        nalloc_page_id_equal(slab, queued)) {
      return false;
    }
    if (!nalloc_page_id_is_valid(cycle_start)) {
      cycle_start = queued;
    } else if (nalloc_page_id_equal(queued, cycle_start)) {
      return true;
    }
    nalloc_page_id next = nalloc_page_id_invalid();
    if (!nalloc_small_slabs_try_link_decode(
            nalloc_small_slabs_link_read(layout, queued), layout, &next) ||
        !nalloc_page_id_is_valid(next)) {
      return false;
    }
    uint16_t page_advance = 0U;
    nalloc_small_slab_snapshot snapshot;
    if (nalloc_small_slab_poll_snapshot(layout, arena->owner, queued, &snapshot,
                                        &page_advance) !=
            NALLOC_SMALL_SLAB_PROBE_READY ||
        snapshot.size_class.value != size_class.value ||
        page_advance != record->slab_pages) {
      return false;
    }
    if (snapshot.remote_pending != 0U) {
      nalloc_bitmap_drain_result drained;
      if (!nalloc_small_slab_try_drain_remote(layout, arena->owner, size_class,
                                              queued, &drained) ||
          drained.overlap_with_local || drained.returned_count == 0U) {
        return false;
      }
      nalloc_small_slabs_note_return(slabs, size_class, queued);
    }
    nalloc_small_slabs_poll_write(layout, slab, next);
    advanced = (uint16_t)(advanced + page_advance);
  }
  return true;
}

static nalloc_small_slab_result nalloc_small_slabs_abort_created(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor) {
  (void)nalloc_small_slab_retire_empty(arena, layout, size_class, anchor);
  return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                    NALLOC_VM_OK};
}

typedef struct {
  nalloc_page_id tail;
  nalloc_page_id anchor;
  nalloc_page_id next;
  nalloc_small_slab_density_category category;
} nalloc_small_slabs_head;

static void
nalloc_small_slabs_head_read(const nalloc_small_slabs *slabs,
                             const nalloc_geometry_layout *layout,
                             nalloc_class_id size_class, uint16_t slot_count,
                             const nalloc_small_slab_density_policy *policy,
                             nalloc_small_slabs_head *head) {
  const nalloc_page_id tail = slabs->reuse_tail[size_class.value];
  const nalloc_page_id anchor = nalloc_small_slabs_page_decode(
      nalloc_small_slabs_link_read(layout, tail).next_encoded);
  const nalloc_local_bitmap *const local =
      nalloc_small_slab_local_record(layout, anchor);
  const uint16_t available = nalloc_local_bitmap_available(local);
  const nalloc_small_slab_density_category category =
      nalloc_small_slab_density_classify(policy, slot_count, available);
  const nalloc_page_id next = nalloc_small_slabs_page_decode(
      nalloc_small_slabs_link_read(layout, anchor).next_encoded);
  *head = (nalloc_small_slabs_head){
      .tail = tail,
      .anchor = anchor,
      .next = next,
      .category = category,
  };
}

static nalloc_small_slab_outcome nalloc_small_slabs_select_head(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_small_slabs_head head,
    uintptr_t *address) {
  const nalloc_page_id prior = nalloc_small_slabs_page(slabs, size_class);
  nalloc_page_id poll = nalloc_small_slabs_poll_read(layout, prior);
  uintptr_t allocated = 0U;
  if (!nalloc_small_slab_allocate_local(layout, size_class, head.anchor,
                                        &allocated)) {
    return NALLOC_SMALL_SLAB_QUARANTINED;
  }
  if (nalloc_page_id_equal(head.anchor, head.tail)) {
    slabs->reuse_tail[size_class.value] = nalloc_page_id_invalid();
    poll = nalloc_page_id_invalid();
  } else {
    nalloc_small_slabs_link_write(
        layout, head.tail,
        (nalloc_small_slabs_reuse_link){
            .next_encoded = nalloc_small_slabs_page_encode(head.next),
        });
    if (nalloc_page_id_equal(head.anchor, poll)) {
      poll = head.next;
    }
  }
  poll = nalloc_small_slabs_reuse_queue_append(slabs, layout, size_class, prior,
                                               poll);
  nalloc_small_slabs_publish(slabs, size_class, head.anchor);
  nalloc_small_slabs_poll_write(layout, head.anchor, poll);
  *address = allocated;
  return NALLOC_SMALL_SLAB_OK;
}

static nalloc_small_slab_outcome nalloc_small_slabs_try_reuse(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, const nalloc_size_class_record *size_record,
    const nalloc_small_slab_density_policy *policy,
    nalloc_small_slabs_head *head, uintptr_t *address) {
  const uint64_t class_bit = UINT64_C(1) << size_class.value;
  if ((slabs->policy_word & class_bit) != 0U) {
    if (nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class) ||
        !nalloc_small_slabs_reuse_queue_reorder(slabs, layout, size_class,
                                                policy)) {
      return NALLOC_SMALL_SLAB_QUARANTINED;
    }
  }
  *head = (nalloc_small_slabs_head){
      .tail = nalloc_page_id_invalid(),
      .anchor = nalloc_page_id_invalid(),
      .next = nalloc_page_id_invalid(),
      .category = NALLOC_SMALL_SLAB_DENSITY_INVALID,
  };
  if (!nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class)) {
    nalloc_small_slabs_head_read(slabs, layout, size_class,
                                 nalloc_size_class_slot_count(size_record),
                                 policy, head);
    if (head->category == NALLOC_SMALL_SLAB_DENSITY_DENSE ||
        head->category == NALLOC_SMALL_SLAB_DENSITY_EMPTY) {
      return nalloc_small_slabs_select_head(slabs, layout, size_class, *head,
                                            address);
    }
  }
  return NALLOC_SMALL_SLAB_SKIPPED;
}

static nalloc_small_slab_result nalloc_small_slabs_reuse_refill(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    const nalloc_size_class_record *size_record,
    const nalloc_small_slab_density_policy *policy,
    nalloc_small_slabs_head *head, bool retry_current, uintptr_t *address) {
  const nalloc_page_id prior = nalloc_small_slabs_page(slabs, size_class);
  if (retry_current && nalloc_page_id_is_valid(prior)) {
    uintptr_t allocated = 0U;
    if (nalloc_small_slab_allocate_local(layout, size_class, prior,
                                         &allocated)) {
      *address = allocated;
      return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_OK, NALLOC_VM_OK};
    }
  }

  nalloc_small_slab_outcome selected = nalloc_small_slabs_try_reuse(
      slabs, layout, size_class, size_record, policy, head, address);
  if (selected != NALLOC_SMALL_SLAB_SKIPPED) {
    return (nalloc_small_slab_result){selected, NALLOC_VM_OK};
  }

  if (nalloc_page_id_is_valid(prior)) {
    nalloc_bitmap_drain_result drained;
    if (!nalloc_small_slab_try_drain_remote(layout, arena->owner, size_class,
                                            prior, &drained) ||
        drained.overlap_with_local) {
      return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                        NALLOC_VM_OK};
    }
    if (drained.returned_count != 0U) {
      uintptr_t allocated = 0U;
      if (!nalloc_small_slab_allocate_local(layout, size_class, prior,
                                            &allocated)) {
        return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                          NALLOC_VM_OK};
      }
      *address = allocated;
      return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_OK, NALLOC_VM_OK};
    }
  }
  if (!nalloc_small_slabs_poll_remote(
          slabs, arena, layout, size_class,
          nalloc_small_slabs_refill_poll_pages(size_record))) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                      NALLOC_VM_OK};
  }
  if (nalloc_page_id_is_valid(prior)) {
    uintptr_t allocated = 0U;
    if (nalloc_small_slab_allocate_local(layout, size_class, prior,
                                         &allocated)) {
      *address = allocated;
      return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_OK, NALLOC_VM_OK};
    }
  }
  selected = nalloc_small_slabs_try_reuse(slabs, layout, size_class,
                                          size_record, policy, head, address);
  if (selected != NALLOC_SMALL_SLAB_SKIPPED) {
    return (nalloc_small_slab_result){selected, NALLOC_VM_OK};
  }

  return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_NO_CAPACITY,
                                    NALLOC_VM_OK};
}

nalloc_small_slab_result nalloc_small_slabs_reuse_transition(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address) {
  nalloc_small_slabs_head head;
  return nalloc_small_slabs_reuse_refill(
      slabs, arena, layout, size_class,
      nalloc_size_class_record_for(size_class), policy, &head, true, address);
}

nalloc_small_slab_result nalloc_small_slabs_exhausted_transition(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address) {
  nalloc_small_slabs_head head;
  return nalloc_small_slabs_reuse_refill(
      slabs, arena, layout, size_class,
      nalloc_size_class_record_for(size_class), policy, &head, false, address);
}

nalloc_small_slab_result nalloc_small_slabs_allocate_transition(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_record_for(size_class);
  nalloc_small_slabs_head head;
  const nalloc_small_slab_result reused = nalloc_small_slabs_reuse_refill(
      slabs, arena, layout, size_class, size_record, policy, &head, true,
      address);
  if (reused.outcome != NALLOC_SMALL_SLAB_NO_CAPACITY) {
    return reused;
  }
  const nalloc_page_id prior = nalloc_small_slabs_page(slabs, size_class);

  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_small_slabs_reuse_queue_can_append(slabs, layout, size_class,
                                                 prior)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                      NALLOC_VM_OK};
  }

  nalloc_page_id replacement = nalloc_page_id_invalid();
  const nalloc_small_slab_result created = nalloc_small_slab_create(
      arena, layout, backend, size_class, start_entry, &replacement);
  if (created.outcome != NALLOC_SMALL_SLAB_OK) {
    if (created.outcome == NALLOC_SMALL_SLAB_NO_CAPACITY &&
        policy->allow_sparse_fallback && nalloc_page_id_is_valid(head.anchor) &&
        head.category == NALLOC_SMALL_SLAB_DENSITY_SPARSE) {
      return (nalloc_small_slab_result){
          nalloc_small_slabs_select_head(slabs, layout, size_class, head,
                                         address),
          NALLOC_VM_OK};
    }
    return created;
  }
  uintptr_t allocated = 0U;
  if (!nalloc_small_slab_allocate_local(layout, size_class, replacement,
                                        &allocated)) {
    return nalloc_small_slabs_abort_created(arena, layout, size_class,
                                            replacement);
  }
  nalloc_page_id poll = nalloc_page_id_invalid();
  if (nalloc_page_id_is_valid(prior)) {
    poll = nalloc_small_slabs_poll_read(layout, prior);
    poll = nalloc_small_slabs_reuse_queue_append(slabs, layout, size_class,
                                                 prior, poll);
  }
  nalloc_small_slabs_publish(slabs, size_class, replacement);
  nalloc_small_slabs_poll_write(layout, replacement, poll);
  *address = allocated;
  return created;
}

nalloc_small_slab_result nalloc_small_slabs_install_created(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id replacement, uintptr_t *address) {
  if (slabs == NULL || arena == NULL || address == NULL ||
      !nalloc_owner_token_is_valid(arena->owner) ||
      !nalloc_small_slabs_is_canonical(slabs, layout) ||
      nalloc_size_class_try_record(size_class) == NULL ||
      !nalloc_page_id_is_valid(replacement)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID,
                                      NALLOC_VM_INVALID_ARGUMENT};
  }
  const nalloc_page_id prior = nalloc_small_slabs_page(slabs, size_class);
  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_small_slabs_reuse_queue_can_append(slabs, layout, size_class,
                                                 prior)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                      NALLOC_VM_OK};
  }
  uintptr_t allocated = 0U;
  if (!nalloc_small_slab_allocate_local(layout, size_class, replacement,
                                        &allocated)) {
    return nalloc_small_slabs_abort_created(arena, layout, size_class,
                                            replacement);
  }
  nalloc_page_id poll = nalloc_page_id_invalid();
  if (nalloc_page_id_is_valid(prior)) {
    poll = nalloc_small_slabs_poll_read(layout, prior);
    poll = nalloc_small_slabs_reuse_queue_append(slabs, layout, size_class,
                                                 prior, poll);
  }
  nalloc_small_slabs_publish(slabs, size_class, replacement);
  nalloc_small_slabs_poll_write(layout, replacement, poll);
  ++slabs->shared_slab_count;
  *address = allocated;
  return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_OK, NALLOC_VM_OK};
}

typedef struct {
  nalloc_page_id prior;
  nalloc_page_id next;
  bool linked;
} nalloc_small_slabs_unlink;

static bool nalloc_small_slabs_find_unlink(const nalloc_small_slabs *slabs,
                                           const nalloc_page_arena *arena,
                                           const nalloc_geometry_layout *layout,
                                           nalloc_class_id size_class,
                                           nalloc_page_id target,
                                           nalloc_small_slabs_unlink *unlink) {
  (void)arena;
  const uint16_t reuse_limit = NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY;
  if (nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class)) {
    *unlink = (nalloc_small_slabs_unlink){
        .prior = nalloc_page_id_invalid(),
        .next = nalloc_page_id_invalid(),
        .linked = false,
    };
    return true;
  }
  const nalloc_page_id tail = slabs->reuse_tail[size_class.value];
  uint16_t ignored_tail_cursor = 0U;
  if (!nalloc_small_slabs_page_is_bounded(layout, tail, &ignored_tail_cursor)) {
    return false;
  }
  nalloc_page_id cursor = nalloc_page_id_invalid();
  if (!nalloc_small_slabs_try_link_decode(
          nalloc_small_slabs_link_read(layout, tail), layout, &cursor) ||
      !nalloc_page_id_is_valid(cursor)) {
    return false;
  }
  const nalloc_page_id first = cursor;
  nalloc_page_id prior = tail;
  for (uint16_t visited = 0U; visited < reuse_limit; ++visited) {
    uint16_t ignored_cursor = 0U;
    if (!nalloc_small_slabs_page_is_bounded(layout, cursor, &ignored_cursor)) {
      return false;
    }
    nalloc_page_id next = nalloc_page_id_invalid();
    if (!nalloc_small_slabs_try_link_decode(
            nalloc_small_slabs_link_read(layout, cursor), layout, &next) ||
        !nalloc_page_id_is_valid(next)) {
      return false;
    }
    if (nalloc_page_id_equal(cursor, target)) {
      *unlink = (nalloc_small_slabs_unlink){
          .prior = prior,
          .next = next,
          .linked = true,
      };
      return true;
    }
    if (nalloc_page_id_equal(cursor, tail)) {
      if (!nalloc_page_id_equal(next, first)) {
        return false;
      }
      *unlink = (nalloc_small_slabs_unlink){
          .prior = nalloc_page_id_invalid(),
          .next = nalloc_page_id_invalid(),
          .linked = false,
      };
      return true;
    }
    if (nalloc_page_id_equal(next, first)) {
      return false;
    }
    prior = cursor;
    cursor = next;
  }
  return false;
}

static bool nalloc_small_slabs_retire_known_empty_canonical(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id anchor) {
  const uint64_t class_bit = UINT64_C(1) << size_class.value;
  const nalloc_page_id slab = nalloc_small_slabs_page(slabs, size_class);
  const bool retire_slab = nalloc_page_id_equal(slab, anchor);
  const nalloc_page_id tail = slabs->reuse_tail[size_class.value];
  const bool queue_empty = !nalloc_page_id_is_valid(tail);
  nalloc_small_slabs_unlink unlink = {
      .prior = nalloc_page_id_invalid(),
      .next = nalloc_page_id_invalid(),
      .linked = false,
  };
  nalloc_page_id promotion = nalloc_page_id_invalid();
  nalloc_page_id promotion_next = nalloc_page_id_invalid();
  nalloc_page_id poll = nalloc_page_id_invalid();
  if (!queue_empty) {
    uint16_t ignored_cursor = 0U;
    if (!nalloc_small_slabs_page_is_bounded(layout, slab, &ignored_cursor)) {
      return false;
    }
    poll = nalloc_small_slabs_poll_read(layout, slab);
    if (!nalloc_small_slabs_page_is_bounded(layout, poll, &ignored_cursor)) {
      return false;
    }
  }
  if (retire_slab && !queue_empty) {
    uint16_t ignored_cursor = 0U;
    if (!nalloc_small_slabs_page_is_bounded(layout, tail, &ignored_cursor) ||
        !nalloc_small_slabs_try_link_decode(
            nalloc_small_slabs_link_read(layout, tail), layout, &promotion) ||
        !nalloc_page_id_is_valid(promotion) ||
        !nalloc_small_slabs_page_is_bounded(layout, promotion,
                                            &ignored_cursor) ||
        !nalloc_small_slabs_try_link_decode(
            nalloc_small_slabs_link_read(layout, promotion), layout,
            &promotion_next) ||
        !nalloc_page_id_is_valid(promotion_next) ||
        !nalloc_small_slabs_page_is_bounded(layout, promotion_next,
                                            &ignored_cursor) ||
        (nalloc_page_id_equal(promotion, tail) !=
         nalloc_page_id_equal(promotion, promotion_next))) {
      return false;
    }
  } else if (!retire_slab &&
             (!nalloc_small_slabs_find_unlink(slabs, arena, layout, size_class,
                                              anchor, &unlink) ||
              !unlink.linked)) {
    return false;
  }
  nalloc_page_id container = nalloc_page_id_invalid();
  const bool shared =
      nalloc_small_slab_page_container(layout, anchor, &container);
  (void)container;
  if ((shared && slabs->shared_slab_count == 0U) ||
      !nalloc_small_slab_retire_empty(arena, layout, size_class, anchor)) {
    return false;
  }

  if (retire_slab) {
    if (queue_empty) {
      slabs->slab[size_class.value] = nalloc_slab_ref_exhausted();
    } else if (nalloc_page_id_equal(promotion, tail)) {
      slabs->reuse_tail[size_class.value] = nalloc_page_id_invalid();
      nalloc_small_slabs_publish(slabs, size_class, promotion);
      nalloc_small_slabs_poll_write(layout, promotion,
                                    nalloc_page_id_invalid());
    } else {
      nalloc_small_slabs_link_write(
          layout, tail,
          (nalloc_small_slabs_reuse_link){
              .next_encoded = nalloc_small_slabs_page_encode(promotion_next),
          });
      if (nalloc_page_id_equal(promotion, poll)) {
        poll = promotion_next;
      }
      nalloc_small_slabs_publish(slabs, size_class, promotion);
      nalloc_small_slabs_poll_write(layout, promotion, poll);
    }
  } else if (nalloc_page_id_equal(anchor, tail) &&
             nalloc_page_id_equal(anchor, unlink.next)) {
    slabs->reuse_tail[size_class.value] = nalloc_page_id_invalid();
    nalloc_small_slabs_poll_write(layout, slab, nalloc_page_id_invalid());
  } else {
    nalloc_small_slabs_link_write(
        layout, unlink.prior,
        (nalloc_small_slabs_reuse_link){
            .next_encoded = nalloc_small_slabs_page_encode(unlink.next),
        });
    if (nalloc_page_id_equal(anchor, tail)) {
      slabs->reuse_tail[size_class.value] = unlink.prior;
    }
    if (nalloc_page_id_equal(anchor, poll)) {
      nalloc_small_slabs_poll_write(layout, slab, unlink.next);
    }
  }
  if (nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class)) {
    slabs->policy_word &= ~class_bit;
  }
  if (shared) {
    --slabs->shared_slab_count;
  }
  return true;
}

bool nalloc_small_slabs_retire_known_empty(nalloc_small_slabs *slabs,
                                           nalloc_page_arena *arena,
                                           const nalloc_geometry_layout *layout,
                                           nalloc_class_id size_class,
                                           nalloc_page_id anchor) {
  return slabs != NULL && arena != NULL &&
         nalloc_size_class_try_record(size_class) != NULL &&
         nalloc_page_id_is_valid(anchor) &&
         nalloc_small_slabs_is_canonical(slabs, layout) &&
         nalloc_small_slabs_retire_known_empty_canonical(slabs, arena, layout,
                                                         size_class, anchor);
}

static bool nalloc_small_slabs_is_empty_after_drain(
    nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, bool *empty) {
  return nalloc_small_slab_try_empty_after_drain(layout, arena->owner,
                                                 size_class, anchor, empty);
}

nalloc_small_slab_outcome
nalloc_small_slabs_release_one_empty(nalloc_small_slabs *slabs,
                                     nalloc_page_arena *arena,
                                     const nalloc_geometry_layout *layout) {
  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    const nalloc_page_id slab = nalloc_small_slabs_page(slabs, size_class);
    if (!nalloc_page_id_is_valid(slab)) {
      continue;
    }
    bool empty = false;
    if (!nalloc_small_slabs_is_empty_after_drain(arena, layout, size_class,
                                                 slab, &empty)) {
      return NALLOC_SMALL_SLAB_QUARANTINED;
    }
    if (empty) {
      return nalloc_small_slabs_retire_known_empty_canonical(
                 slabs, arena, layout, size_class, slab)
                 ? NALLOC_SMALL_SLAB_OK
                 : NALLOC_SMALL_SLAB_QUARANTINED;
    }
  }
  return NALLOC_SMALL_SLAB_NO_CAPACITY;
}

static bool nalloc_small_slabs_retire_queued_empty(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class) {
  if (nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class)) {
    return true;
  }
  const uint16_t queue_limit = NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY;
  const nalloc_page_id tail = slabs->reuse_tail[size_class.value];
  nalloc_page_id cursor = nalloc_page_id_invalid();
  uint16_t ignored_cursor = 0U;
  if (queue_limit == 0U ||
      !nalloc_small_slabs_page_is_bounded(layout, tail, &ignored_cursor) ||
      !nalloc_small_slabs_try_link_decode(
          nalloc_small_slabs_link_read(layout, tail), layout, &cursor) ||
      !nalloc_page_id_is_valid(cursor)) {
    return false;
  }
  const nalloc_page_id first = cursor;
  for (uint16_t visited = 0U; visited < queue_limit; ++visited) {
    nalloc_page_id next = nalloc_page_id_invalid();
    if (!nalloc_small_slabs_page_is_bounded(layout, cursor, &ignored_cursor) ||
        !nalloc_small_slabs_try_link_decode(
            nalloc_small_slabs_link_read(layout, cursor), layout, &next) ||
        !nalloc_page_id_is_valid(next)) {
      return false;
    }
    bool empty = false;
    if (!nalloc_small_slabs_is_empty_after_drain(arena, layout, size_class,
                                                 cursor, &empty)) {
      return false;
    }
    if (empty) {
      return nalloc_small_slabs_retire_known_empty_canonical(
          slabs, arena, layout, size_class, cursor);
    }
    if (nalloc_page_id_equal(cursor, tail)) {
      return nalloc_page_id_equal(next, first);
    }
    if (nalloc_page_id_equal(next, first)) {
      return false;
    }
    cursor = next;
  }
  return false;
}

static bool nalloc_small_slabs_retire_empty_current(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    uint16_t page_limit, uint16_t *retired_pages, bool *live) {
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  if (record == NULL) {
    return false;
  }
  *live = false;
  for (;;) {
    const nalloc_page_id slab = nalloc_small_slabs_page(slabs, size_class);
    if (!nalloc_page_id_is_valid(slab)) {
      return nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class);
    }
    uint16_t ignored_cursor = 0U;
    bool empty = false;
    if (!nalloc_small_slabs_page_is_bounded(layout, slab, &ignored_cursor) ||
        !nalloc_small_slabs_is_empty_after_drain(arena, layout, size_class,
                                                 slab, &empty)) {
      return false;
    }
    if (!empty) {
      *live = true;
      return true;
    }
    const uint16_t slab_pages = (uint16_t)record->slab_pages;
    if (slab_pages > page_limit ||
        *retired_pages > (uint16_t)(page_limit - slab_pages)) {
      return false;
    }
    if (!nalloc_small_slabs_retire_known_empty_canonical(slabs, arena, layout,
                                                         size_class, slab)) {
      return false;
    }
    *retired_pages = (uint16_t)(*retired_pages + slab_pages);
  }
}

bool nalloc_small_slabs_retire_empty_pass(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout) {
  if (slabs == NULL || arena == NULL ||
      !nalloc_owner_token_is_valid(arena->owner) ||
      arena->chunk_count > NALLOC_PAGE_ARENA_CHUNK_CAPACITY ||
      !nalloc_small_slabs_is_canonical(slabs, layout)) {
    return false;
  }
  const uint16_t page_limit = NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY;
  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    uint16_t retired_pages = 0U;
    bool live = false;
    if (!nalloc_small_slabs_retire_empty_current(slabs, arena, layout,
                                                 size_class, page_limit,
                                                 &retired_pages, &live) ||
        (live && !nalloc_small_slabs_retire_queued_empty(slabs, arena, layout,
                                                         size_class))) {
      return false;
    }
  }
  return true;
}

bool nalloc_small_slabs_check_live(nalloc_small_slabs *slabs,
                                   nalloc_page_arena *arena,
                                   const nalloc_geometry_layout *layout,
                                   bool *live) {
  if (slabs == NULL || arena == NULL || live == NULL ||
      !nalloc_owner_token_is_valid(arena->owner) ||
      !nalloc_small_slabs_is_canonical(slabs, layout)) {
    return false;
  }
  bool found = false;
  for (uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    const nalloc_page_id slab = nalloc_small_slabs_page(slabs, size_class);
    if (nalloc_page_id_is_valid(slab)) {
      bool empty = false;
      if (!nalloc_small_slabs_is_empty_after_drain(arena, layout, size_class,
                                                   slab, &empty)) {
        return false;
      }
      found = found || !empty;
    }
    if (nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class)) {
      continue;
    }
    const nalloc_page_id tail = slabs->reuse_tail[value];
    nalloc_page_id cursor = nalloc_page_id_invalid();
    uint16_t ignored = 0U;
    if (!nalloc_small_slabs_page_is_bounded(layout, tail, &ignored) ||
        !nalloc_small_slabs_try_link_decode(
            nalloc_small_slabs_link_read(layout, tail), layout, &cursor) ||
        !nalloc_page_id_is_valid(cursor)) {
      return false;
    }
    const nalloc_page_id first = cursor;
    for (uint16_t visited = 0U;
         visited < NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY; ++visited) {
      nalloc_page_id next = nalloc_page_id_invalid();
      if (!nalloc_small_slabs_page_is_bounded(layout, cursor, &ignored) ||
          nalloc_page_id_equal(cursor, slab) ||
          !nalloc_small_slabs_try_link_decode(
              nalloc_small_slabs_link_read(layout, cursor), layout, &next) ||
          !nalloc_page_id_is_valid(next)) {
        return false;
      }
      bool empty = false;
      if (!nalloc_small_slabs_is_empty_after_drain(arena, layout, size_class,
                                                   cursor, &empty)) {
        return false;
      }
      found = found || !empty;
      if (nalloc_page_id_equal(cursor, tail)) {
        if (!nalloc_page_id_equal(next, first)) {
          return false;
        }
        break;
      }
      if (nalloc_page_id_equal(next, first)) {
        return false;
      }
      cursor = next;
      if (visited + UINT16_C(1) == NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY) {
        return false;
      }
    }
  }
  *live = found;
  return true;
}

bool nalloc_small_slabs_retire_empty(nalloc_small_slabs *slabs,
                                     nalloc_page_arena *arena,
                                     const nalloc_geometry_layout *layout,
                                     nalloc_class_id size_class) {
  if (slabs == NULL || size_class.value >= NALLOC_SIZE_CLASS_COUNT) {
    return false;
  }
  return nalloc_small_slabs_retire_known_empty(
      slabs, arena, layout, size_class,
      nalloc_small_slabs_page(slabs, size_class));
}
