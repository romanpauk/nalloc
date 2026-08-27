#ifndef NALLOC_INTERNAL_DESCRIPTOR_H
#define NALLOC_INTERNAL_DESCRIPTOR_H

#include <stdbool.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/generated/descriptor_layout.h"
#include "nalloc/internal/id.h"
#include "nalloc/internal/prepared_run.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_page_kind;

#define NALLOC_PAGE_KIND_UNUSED UINT8_C(0)
#define NALLOC_PAGE_KIND_SLAB UINT8_C(1)
#define NALLOC_PAGE_KIND_LARGE UINT8_C(3)
#define NALLOC_PAGE_KIND_INTERNAL_GUARD UINT8_C(4)
#define NALLOC_PAGE_KIND_RETAINED UINT8_C(5)
#define NALLOC_PAGE_KIND_QUARANTINED UINT8_C(6)
#define NALLOC_PAGE_KIND_PREPARED_RUN UINT8_C(8)

/* Live descriptors carry the physical state that retirement must preserve.
 * The bit positions are common to slab and span flag fields. */
#define NALLOC_PAGE_DESCRIPTOR_FLAG_COMMITTED UINT8_C(1)
#define NALLOC_PAGE_DESCRIPTOR_FLAG_ZEROED UINT8_C(2)

typedef struct {
  uint64_t bits;
} nalloc_page_descriptor;

typedef uint8_t nalloc_descriptor_span_free_state;

#define NALLOC_DESCRIPTOR_SPAN_FRESH UINT8_C(0)
#define NALLOC_DESCRIPTOR_SPAN_RETAINED UINT8_C(1)
#define NALLOC_DESCRIPTOR_SPAN_MIXED UINT8_C(2)

typedef struct {
  nalloc_owner_token owner;
  nalloc_chunk_page_id anchor;
  nalloc_class_id size_class;
  uint8_t shape_id;
  uint8_t flags;
} nalloc_slab_descriptor_fields;

typedef struct {
  nalloc_page_id anchor;
  uint8_t flags;
} nalloc_large_descriptor_fields;

typedef struct {
  uint64_t requested_size;
  uint32_t page_count;
  uint8_t flags;
} nalloc_prepared_run_descriptor_fields;

#define NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_SHIFT UINT32_C(4)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_BITS UINT32_C(20)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_MASK                         \
  (UINT64_C(0xfffff) << NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_SHIFT)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_SHIFT UINT32_C(24)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_BITS UINT32_C(32)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_MASK                            \
  (UINT64_C(0xffffffff) << NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_SHIFT)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_SHIFT UINT32_C(56)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_BITS UINT32_C(2)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_MASK                              \
  (UINT64_C(0x3) << NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_SHIFT)
#define NALLOC_DESCRIPTOR_PREPARED_RUN_RESERVED_MASK                           \
  (~(NALLOC_DESCRIPTOR_KIND_MASK |                                             \
     NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_MASK |                          \
     NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_MASK |                             \
     NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_MASK))

#define NALLOC_DESCRIPTOR_KIND_MASK                                            \
  (NALLOC_DESCRIPTOR_KIND_VALUE_MASK << NALLOC_DESCRIPTOR_KIND_SHIFT)
#define NALLOC_DESCRIPTOR_SLAB_CLASS_MASK                                      \
  (NALLOC_DESCRIPTOR_SLAB_CLASS_VALUE_MASK                                     \
   << NALLOC_DESCRIPTOR_SLAB_CLASS_SHIFT)
#define NALLOC_DESCRIPTOR_SLAB_ANCHOR_MASK                                     \
  (NALLOC_DESCRIPTOR_SLAB_ANCHOR_VALUE_MASK                                    \
   << NALLOC_DESCRIPTOR_SLAB_ANCHOR_SHIFT)
#define NALLOC_DESCRIPTOR_SLAB_OWNER_MASK                                      \
  (NALLOC_DESCRIPTOR_SLAB_OWNER_VALUE_MASK                                     \
   << NALLOC_DESCRIPTOR_SLAB_OWNER_SHIFT)
#define NALLOC_DESCRIPTOR_SLAB_SHAPE_MASK                                      \
  (NALLOC_DESCRIPTOR_SLAB_SHAPE_VALUE_MASK                                     \
   << NALLOC_DESCRIPTOR_SLAB_SHAPE_SHIFT)
#define NALLOC_DESCRIPTOR_SLAB_FLAGS_MASK                                      \
  (NALLOC_DESCRIPTOR_SLAB_FLAGS_VALUE_MASK                                     \
   << NALLOC_DESCRIPTOR_SLAB_FLAGS_SHIFT)
#define NALLOC_DESCRIPTOR_SPAN_ANCHOR_MASK                                     \
  (NALLOC_DESCRIPTOR_SPAN_ANCHOR_VALUE_MASK                                    \
   << NALLOC_DESCRIPTOR_SPAN_ANCHOR_SHIFT)
#define NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_MASK                                 \
  (NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_VALUE_MASK                                \
   << NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_SHIFT)
#define NALLOC_DESCRIPTOR_SPAN_FLAGS_MASK                                      \
  (NALLOC_DESCRIPTOR_SPAN_FLAGS_VALUE_MASK                                     \
   << NALLOC_DESCRIPTOR_SPAN_FLAGS_SHIFT)

#if defined(__cplusplus)
static_assert(sizeof(nalloc_page_descriptor) == NALLOC_DESCRIPTOR_BYTES);
static_assert((NALLOC_DESCRIPTOR_KIND_MASK | NALLOC_DESCRIPTOR_SLAB_CLASS_MASK |
               NALLOC_DESCRIPTOR_SLAB_ANCHOR_MASK |
               NALLOC_DESCRIPTOR_SLAB_OWNER_MASK |
               NALLOC_DESCRIPTOR_SLAB_SHAPE_MASK |
               NALLOC_DESCRIPTOR_SLAB_FLAGS_MASK) == UINT64_MAX);
static_assert((NALLOC_DESCRIPTOR_KIND_MASK |
               NALLOC_DESCRIPTOR_SPAN_ANCHOR_MASK |
               NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_MASK |
               NALLOC_DESCRIPTOR_SPAN_FLAGS_MASK) == UINT64_MAX);
static_assert((NALLOC_DESCRIPTOR_KIND_MASK |
               NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_MASK |
               NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_MASK |
               NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_MASK |
               NALLOC_DESCRIPTOR_PREPARED_RUN_RESERVED_MASK) == UINT64_MAX);
#else
_Static_assert(sizeof(nalloc_page_descriptor) == NALLOC_DESCRIPTOR_BYTES,
               "page descriptors must remain eight bytes");
_Static_assert((NALLOC_DESCRIPTOR_KIND_MASK |
                NALLOC_DESCRIPTOR_SLAB_CLASS_MASK |
                NALLOC_DESCRIPTOR_SLAB_ANCHOR_MASK |
                NALLOC_DESCRIPTOR_SLAB_OWNER_MASK |
                NALLOC_DESCRIPTOR_SLAB_SHAPE_MASK |
                NALLOC_DESCRIPTOR_SLAB_FLAGS_MASK) == UINT64_MAX,
               "slab descriptor fields must consume 64 bits");
_Static_assert((NALLOC_DESCRIPTOR_KIND_MASK |
                NALLOC_DESCRIPTOR_SPAN_ANCHOR_MASK |
                NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_MASK |
                NALLOC_DESCRIPTOR_SPAN_FLAGS_MASK) == UINT64_MAX,
               "span descriptor fields must consume 64 bits");
_Static_assert((NALLOC_DESCRIPTOR_KIND_MASK |
                NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_MASK |
                NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_MASK |
                NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_MASK |
                NALLOC_DESCRIPTOR_PREPARED_RUN_RESERVED_MASK) == UINT64_MAX,
               "prepared-run descriptor fields must cover 64 bits");
#endif

bool nalloc_page_descriptor_make_slab(nalloc_slab_descriptor_fields fields,
                                      nalloc_page_descriptor *descriptor);
bool nalloc_page_descriptor_make_prepared_run(
    nalloc_prepared_run_descriptor_fields fields,
    nalloc_page_descriptor *descriptor);
bool nalloc_page_descriptor_make_large(nalloc_large_descriptor_fields fields,
                                       nalloc_page_descriptor *descriptor);
bool nalloc_page_descriptor_is_canonical(nalloc_page_descriptor descriptor);

static inline nalloc_page_descriptor
nalloc_page_descriptor_from_raw(uint64_t bits) {
  const nalloc_page_descriptor descriptor = {bits};
  return descriptor;
}

static inline nalloc_page_descriptor nalloc_page_descriptor_unused(void) {
  return nalloc_page_descriptor_from_raw(NALLOC_PAGE_KIND_UNUSED);
}

static inline nalloc_page_descriptor
nalloc_page_descriptor_internal_guard(void) {
  return nalloc_page_descriptor_from_raw(NALLOC_PAGE_KIND_INTERNAL_GUARD);
}

static inline nalloc_page_descriptor nalloc_page_descriptor_retained(void) {
  return nalloc_page_descriptor_from_raw(NALLOC_PAGE_KIND_RETAINED);
}

static inline nalloc_page_descriptor nalloc_page_descriptor_quarantined(void) {
  return nalloc_page_descriptor_from_raw(NALLOC_PAGE_KIND_QUARANTINED);
}

static inline uint64_t
nalloc_page_descriptor_raw(nalloc_page_descriptor descriptor) {
  return descriptor.bits;
}

static inline nalloc_page_kind
nalloc_page_descriptor_kind(nalloc_page_descriptor descriptor) {
  return (nalloc_page_kind)((descriptor.bits >> NALLOC_DESCRIPTOR_KIND_SHIFT) &
                            NALLOC_DESCRIPTOR_KIND_VALUE_MASK);
}

static inline bool
nalloc_page_descriptor_is_free(nalloc_page_descriptor descriptor) {
  return descriptor.bits == NALLOC_PAGE_KIND_UNUSED ||
         descriptor.bits == NALLOC_PAGE_KIND_RETAINED;
}

static inline nalloc_class_id
nalloc_page_descriptor_slab_class(nalloc_page_descriptor descriptor) {
  return nalloc_class_id_make(
      (uint8_t)((descriptor.bits >> NALLOC_DESCRIPTOR_SLAB_CLASS_SHIFT) &
                NALLOC_DESCRIPTOR_SLAB_CLASS_VALUE_MASK));
}

static inline nalloc_chunk_page_id
nalloc_page_descriptor_slab_anchor(nalloc_page_descriptor descriptor) {
  return nalloc_chunk_page_id_make(
      (uint16_t)((descriptor.bits >> NALLOC_DESCRIPTOR_SLAB_ANCHOR_SHIFT) &
                 NALLOC_DESCRIPTOR_SLAB_ANCHOR_VALUE_MASK));
}

static inline nalloc_owner_token
nalloc_page_descriptor_slab_owner(nalloc_page_descriptor descriptor) {
  return nalloc_owner_token_make(
      (uint32_t)((descriptor.bits >> NALLOC_DESCRIPTOR_SLAB_OWNER_SHIFT) &
                 NALLOC_DESCRIPTOR_SLAB_OWNER_VALUE_MASK));
}

static inline uint8_t
nalloc_page_descriptor_slab_shape(nalloc_page_descriptor descriptor) {
  return (uint8_t)((descriptor.bits >> NALLOC_DESCRIPTOR_SLAB_SHAPE_SHIFT) &
                   NALLOC_DESCRIPTOR_SLAB_SHAPE_VALUE_MASK);
}

static inline uint8_t
nalloc_page_descriptor_slab_flags(nalloc_page_descriptor descriptor) {
  return (uint8_t)((descriptor.bits >> NALLOC_DESCRIPTOR_SLAB_FLAGS_SHIFT) &
                   NALLOC_DESCRIPTOR_SLAB_FLAGS_VALUE_MASK);
}

static inline nalloc_page_id
nalloc_page_descriptor_span_anchor(nalloc_page_descriptor descriptor) {
  return nalloc_page_id_make(
      (uint32_t)((descriptor.bits >> NALLOC_DESCRIPTOR_SPAN_ANCHOR_SHIFT) &
                 NALLOC_DESCRIPTOR_SPAN_ANCHOR_VALUE_MASK));
}

static inline uint32_t
nalloc_page_descriptor_span_page_count(nalloc_page_descriptor descriptor) {
  return (
      uint32_t)((descriptor.bits >> NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_SHIFT) &
                NALLOC_DESCRIPTOR_SPAN_PAGE_COUNT_VALUE_MASK);
}

static inline uint8_t
nalloc_page_descriptor_span_flags(nalloc_page_descriptor descriptor) {
  return (uint8_t)((descriptor.bits >> NALLOC_DESCRIPTOR_SPAN_FLAGS_SHIFT) &
                   NALLOC_DESCRIPTOR_SPAN_FLAGS_VALUE_MASK);
}

/* Refill established page-count/request bounds and descriptor accessibility.
 * The repeated medium path uses this single external publication store. */
static inline nalloc_page_descriptor
nalloc_page_descriptor_make_prepared_run_unchecked(uint32_t page_count,
                                                   size_t requested_size,
                                                   uint8_t flags) {
  return nalloc_page_descriptor_from_raw(
      NALLOC_PAGE_KIND_PREPARED_RUN |
      ((uint64_t)(page_count - UINT32_C(1))
       << NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_SHIFT) |
      ((uint64_t)((uint32_t)(requested_size - (size_t)1U))
       << NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_SHIFT) |
      ((uint64_t)flags << NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_SHIFT));
}

static inline uint32_t nalloc_page_descriptor_prepared_run_page_count(
    nalloc_page_descriptor descriptor) {
  return (uint32_t)(((descriptor.bits &
                      NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_MASK) >>
                     NALLOC_DESCRIPTOR_PREPARED_RUN_PAGE_COUNT_SHIFT) +
                    UINT64_C(1));
}

static inline uint64_t nalloc_page_descriptor_prepared_run_requested_size(
    nalloc_page_descriptor descriptor) {
  return ((descriptor.bits & NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_MASK) >>
          NALLOC_DESCRIPTOR_PREPARED_RUN_REQUEST_SHIFT) +
         UINT64_C(1);
}

static inline uint8_t
nalloc_page_descriptor_prepared_run_flags(nalloc_page_descriptor descriptor) {
  return (
      uint8_t)((descriptor.bits & NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_MASK) >>
               NALLOC_DESCRIPTOR_PREPARED_RUN_FLAGS_SHIFT);
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif
