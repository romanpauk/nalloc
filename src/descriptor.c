#include "nalloc/internal/descriptor.h"

#include <stddef.h>

static uint64_t descriptor_field(uint64_t value, uint32_t shift) {
  return value << shift;
}

bool nalloc_page_descriptor_make_slab(nalloc_slab_descriptor_fields fields,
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

static bool make_span(nalloc_page_kind kind,
                      nalloc_span_descriptor_fields fields,
                      bool zero_page_count_is_valid,
                      nalloc_page_descriptor *descriptor) {
  if (descriptor == NULL || !nalloc_page_id_is_valid(fields.anchor) ||
      (!zero_page_count_is_valid && fields.page_count == 0U) ||
      fields.page_count > NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_VALUE_MASK) {
    return false;
  }

  const uint64_t bits =
      kind |
      descriptor_field(fields.anchor.value,
                       NALLOC_DESCRIPTOR_SPAN_ANCHOR_SHIFT) |
      descriptor_field(fields.page_count,
                       NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_SHIFT) |
      descriptor_field(fields.flags, NALLOC_DESCRIPTOR_SPAN_FLAGS_SHIFT);
  *descriptor = nalloc_page_descriptor_from_raw(bits);
  return true;
}

bool nalloc_page_descriptor_make_page_run(nalloc_span_descriptor_fields fields,
                                          nalloc_page_descriptor *descriptor) {
  return make_span(NALLOC_PAGE_KIND_PAGE_RUN, fields, false, descriptor);
}

bool nalloc_page_descriptor_make_large(nalloc_large_descriptor_fields fields,
                                       nalloc_page_descriptor *descriptor) {
  const nalloc_span_descriptor_fields span_fields = {
      .anchor = fields.anchor,
      .page_count = 0U,
      .flags = fields.flags,
  };
  return make_span(NALLOC_PAGE_KIND_LARGE, span_fields, true, descriptor);
}

bool nalloc_page_descriptor_is_canonical(nalloc_page_descriptor descriptor) {
  switch (nalloc_page_descriptor_kind(descriptor)) {
  case NALLOC_PAGE_KIND_UNUSED:
    return descriptor.bits == NALLOC_PAGE_KIND_UNUSED;
  case NALLOC_PAGE_KIND_SLAB:
    return nalloc_owner_token_is_valid(
        nalloc_page_descriptor_slab_owner(descriptor));
  case NALLOC_PAGE_KIND_PAGE_RUN:
    return nalloc_page_id_is_valid(
               nalloc_page_descriptor_span_anchor(descriptor)) &&
           nalloc_page_descriptor_span_page_count(descriptor) != 0U;
  case NALLOC_PAGE_KIND_LARGE:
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
