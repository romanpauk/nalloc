#include "nalloc/internal/small_slabs.h"

#include <string.h>

/* Cold validating allocation boundaries are separate from the production
 * allocator entry layer's trusted refill path. Tests and untrusted internal
 * callers link this archive object; libnalloc.so does not need it. */

static nalloc_page_id
nalloc_small_slabs_try_link(const nalloc_geometry_layout *layout,
                            nalloc_page_id anchor) {
  uint32_t encoded = 0U;
  memcpy(&encoded, nalloc_small_slab_local_record(layout, anchor)->padding,
         sizeof(encoded));
  return encoded == 0U ? nalloc_page_id_invalid()
                       : nalloc_page_id_make(encoded - UINT32_C(1));
}

static bool
nalloc_small_slabs_queue_is_canonical(const nalloc_small_slabs *slabs,
                                      const nalloc_geometry_layout *layout,
                                      nalloc_class_id size_class) {
  if (nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class)) {
    return true;
  }
  const nalloc_page_id slab = nalloc_small_slabs_page(slabs, size_class);
  const nalloc_page_id tail = slabs->reuse_tail[size_class.value];
  if (!nalloc_page_id_is_valid(slab) || !nalloc_page_id_is_valid(tail) ||
      slab.value >= layout->geometry.page_count ||
      tail.value >= layout->geometry.page_count) {
    return false;
  }
  const nalloc_page_id poll = nalloc_small_slabs_try_link(layout, slab);
  const nalloc_page_id first = nalloc_small_slabs_try_link(layout, tail);
  if (!nalloc_page_id_is_valid(poll) || !nalloc_page_id_is_valid(first) ||
      poll.value >= layout->geometry.page_count ||
      first.value >= layout->geometry.page_count) {
    return false;
  }
  const uint16_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  const uint8_t word_count = nalloc_bitmap_word_count(slot_count);
  nalloc_page_id cursor = first;
  bool found_poll = false;
  for (uint16_t visited = 0U; visited < NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY;
       ++visited) {
    if (!nalloc_page_id_is_valid(cursor) ||
        cursor.value >= layout->geometry.page_count ||
        nalloc_page_id_equal(cursor, slab)) {
      return false;
    }
    const nalloc_local_bitmap *const local =
        nalloc_small_slab_local_record(layout, cursor);
    if (local->slot_count != slot_count || local->word_count != word_count ||
        nalloc_local_bitmap_available(local) > slot_count) {
      return false;
    }
    found_poll = found_poll || nalloc_page_id_equal(cursor, poll);
    const nalloc_page_id next = nalloc_small_slabs_try_link(layout, cursor);
    if (!nalloc_page_id_is_valid(next) ||
        next.value >= layout->geometry.page_count) {
      return false;
    }
    if (nalloc_page_id_equal(cursor, tail)) {
      return found_poll && nalloc_page_id_equal(next, first);
    }
    if (nalloc_page_id_equal(next, first)) {
      return false;
    }
    cursor = next;
  }
  return false;
}

bool nalloc_small_slabs_try_allocate(const nalloc_small_slabs *slabs,
                                     const nalloc_geometry_layout *layout,
                                     nalloc_owner_token owner,
                                     nalloc_class_id size_class,
                                     uintptr_t *address) {
  if (slabs == NULL || address == NULL ||
      nalloc_size_class_try_record(size_class) == NULL) {
    return false;
  }
  const nalloc_page_id anchor = nalloc_small_slabs_page(slabs, size_class);
  return nalloc_page_id_is_valid(anchor) &&
         nalloc_small_slab_try_allocate_local(layout, owner, size_class, anchor,
                                              address);
}

nalloc_small_slab_result nalloc_small_slabs_allocate_slow(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address) {
  const nalloc_size_class_record *const size_record =
      nalloc_size_class_try_record(size_class);
  if (slabs == NULL || arena == NULL || address == NULL ||
      size_record == NULL || !nalloc_small_slabs_is_canonical(slabs, layout) ||
      !nalloc_page_arena_structure_is_canonical(arena, layout) ||
      !nalloc_small_slab_density_policy_is_canonical(
          policy, nalloc_size_class_slot_count(size_record))) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID,
                                      NALLOC_VM_INVALID_ARGUMENT};
  }
  const nalloc_page_id prior = nalloc_small_slabs_page(slabs, size_class);
  uint16_t available = 0U;
  if (nalloc_page_id_is_valid(prior) &&
      !nalloc_small_slab_try_local_available(layout, arena->owner, size_class,
                                             prior, &available)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_INVALID, NALLOC_VM_OK};
  }
  if (!nalloc_small_slabs_reuse_queue_is_empty(slabs, size_class) &&
      !nalloc_small_slabs_queue_is_canonical(slabs, layout, size_class)) {
    return (nalloc_small_slab_result){NALLOC_SMALL_SLAB_QUARANTINED,
                                      NALLOC_VM_OK};
  }
  return nalloc_small_slabs_allocate_transition(
      slabs, arena, layout, backend, size_class, start_entry, policy, address);
}
