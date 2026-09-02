#include "nalloc/internal/descriptor.h"

#include <stddef.h>

static uint64_t descriptor_field(uint64_t value, uint32_t shift) {
  return value << shift;
}

bool nalloc_page_descriptor_make_slab(
    nalloc_small_slab_descriptor_fields fields,
    nalloc_page_descriptor *descriptor) {
  if (descriptor == NULL ||
      fields.size_class.value > NALLOC_DESCRIPTOR_SLAB_CLASS_VALUE_MASK ||
      fields.anchor.value > NALLOC_DESCRIPTOR_SLAB_ANCHOR_VALUE_MASK ||
      !nalloc_owner_token_is_valid(fields.owner) ||
      fields.shape_id > NALLOC_DESCRIPTOR_SLAB_SHAPE_VALUE_MASK ||
      fields.flags > NALLOC_DESCRIPTOR_SLAB_FLAGS_VALUE_MASK) {
    return false;
  }

  const uint64_t bits =
      NALLOC_PAGE_KIND_SLAB |
      descriptor_field(fields.size_class.value,
                       NALLOC_DESCRIPTOR_SLAB_CLASS_SHIFT) |
      descriptor_field(fields.anchor.value,
                       NALLOC_DESCRIPTOR_SLAB_ANCHOR_SHIFT) |
      descriptor_field(fields.owner.value, NALLOC_DESCRIPTOR_SLAB_OWNER_SHIFT) |
      descriptor_field(fields.shape_id, NALLOC_DESCRIPTOR_SLAB_SHAPE_SHIFT) |
      descriptor_field(fields.flags, NALLOC_DESCRIPTOR_SLAB_FLAGS_SHIFT);
  *descriptor = nalloc_page_descriptor_from_raw(bits);
  return true;
}

bool nalloc_page_descriptor_try_make_slot_range(
    nalloc_slot_range_descriptor_fields fields,
    nalloc_page_descriptor *descriptor) {
  if (descriptor == NULL || fields.slot_count == 0U ||
      fields.slot_count > NALLOC_SLAB_CURSOR_SLOT_COUNT_MAX ||
      fields.requested_size == 0U ||
      fields.requested_size > UINT64_C(0x100000000) ||
      (fields.flags & (uint8_t)~(NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED |
                                 NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED)) != 0U) {
    return false;
  }
  const uint64_t bits =
      NALLOC_PAGE_KIND_SLOT_RANGE |
      descriptor_field((uint64_t)fields.slot_count - UINT64_C(1),
                       NALLOC_DESCRIPTOR_SLOT_RANGE_SLOT_COUNT_SHIFT) |
      descriptor_field(fields.requested_size - UINT64_C(1),
                       NALLOC_DESCRIPTOR_SLOT_RANGE_REQUEST_SHIFT) |
      descriptor_field(fields.flags, NALLOC_DESCRIPTOR_SLOT_RANGE_FLAGS_SHIFT);
  *descriptor = nalloc_page_descriptor_from_raw(bits);
  return true;
}

bool nalloc_page_descriptor_make_extent(nalloc_extent_descriptor_fields fields,
                                        nalloc_page_descriptor *descriptor) {
  if (descriptor == NULL || !nalloc_page_id_is_valid(fields.anchor)) {
    return false;
  }
  *descriptor = nalloc_page_descriptor_from_raw(
      NALLOC_PAGE_KIND_EXTENT |
      descriptor_field(fields.anchor.value,
                       NALLOC_DESCRIPTOR_SPAN_ANCHOR_SHIFT) |
      descriptor_field(fields.flags, NALLOC_DESCRIPTOR_SPAN_FLAGS_SHIFT));
  return true;
}

bool nalloc_page_descriptor_is_canonical(nalloc_page_descriptor descriptor) {
  switch (nalloc_page_descriptor_kind(descriptor)) {
  case NALLOC_PAGE_KIND_UNUSED:
    return descriptor.bits == NALLOC_PAGE_KIND_UNUSED;
  case NALLOC_PAGE_KIND_SLAB:
    return nalloc_owner_token_is_valid(
        nalloc_page_descriptor_slab_owner(descriptor));
  case NALLOC_PAGE_KIND_SLOT_RANGE:
    return (descriptor.bits & NALLOC_DESCRIPTOR_SLOT_RANGE_RESERVED_MASK) ==
               0U &&
           (nalloc_page_descriptor_slot_range_flags(descriptor) &
            (uint8_t)~(NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED |
                       NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED)) == 0U &&
           (nalloc_page_descriptor_slot_range_flags(descriptor) &
            NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED) != 0U;
  case NALLOC_PAGE_KIND_EXTENT:
    return nalloc_page_id_is_valid(
               nalloc_page_descriptor_span_anchor(descriptor)) &&
           nalloc_page_descriptor_span_page_count(descriptor) == 0U;
  case NALLOC_PAGE_KIND_INTERNAL_GUARD:
    return descriptor.bits == NALLOC_PAGE_KIND_INTERNAL_GUARD;
  case NALLOC_PAGE_KIND_RETAINED:
    return descriptor.bits == NALLOC_PAGE_KIND_RETAINED;
  case NALLOC_PAGE_KIND_QUARANTINED:
    return descriptor.bits == NALLOC_PAGE_KIND_QUARANTINED;
  default:
    return false;
  }
}
