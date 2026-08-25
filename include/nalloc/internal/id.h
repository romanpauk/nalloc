#ifndef NALLOC_INTERNAL_ID_H
#define NALLOC_INTERNAL_ID_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  uint32_t value;
} nalloc_page_id;

/* Zero is the naturally exhausted TLS representation. Published page IDs are
 * biased by one so an uninitialized active table cannot name payload page 0. */
typedef struct {
  uint32_t value;
} nalloc_active_ref;

typedef struct {
  uint32_t value;
} nalloc_chunk_id;

typedef struct {
  uint32_t value;
} nalloc_owner_token;

typedef struct {
  uint16_t value;
} nalloc_slot_id;

typedef struct {
  uint16_t value;
} nalloc_chunk_page_id;

typedef struct {
  uint8_t value;
} nalloc_class_id;

typedef struct {
  uint16_t value;
} nalloc_extent_id;

typedef struct {
  uint8_t value;
} nalloc_large_zone_id;

typedef struct {
  uint16_t value;
} nalloc_large_group_id;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_page_id) == sizeof(uint32_t));
static_assert(sizeof(nalloc_active_ref) == sizeof(uint32_t));
static_assert(sizeof(nalloc_chunk_id) == sizeof(uint32_t));
static_assert(sizeof(nalloc_owner_token) == sizeof(uint32_t));
static_assert(sizeof(nalloc_slot_id) == sizeof(uint16_t));
static_assert(sizeof(nalloc_chunk_page_id) == sizeof(uint16_t));
static_assert(sizeof(nalloc_class_id) == sizeof(uint8_t));
static_assert(sizeof(nalloc_extent_id) == sizeof(uint16_t));
static_assert(sizeof(nalloc_large_zone_id) == sizeof(uint8_t));
static_assert(sizeof(nalloc_large_group_id) == sizeof(uint16_t));
#else
_Static_assert(sizeof(nalloc_page_id) == sizeof(uint32_t),
               "page IDs must remain compact");
_Static_assert(sizeof(nalloc_active_ref) == sizeof(uint32_t),
               "active references must remain compact");
_Static_assert(sizeof(nalloc_chunk_id) == sizeof(uint32_t),
               "chunk IDs must remain compact");
_Static_assert(sizeof(nalloc_owner_token) == sizeof(uint32_t),
               "owner tokens must remain compact");
_Static_assert(sizeof(nalloc_slot_id) == sizeof(uint16_t),
               "slot IDs must remain compact");
_Static_assert(sizeof(nalloc_chunk_page_id) == sizeof(uint16_t),
               "chunk-local page IDs must remain compact");
_Static_assert(sizeof(nalloc_class_id) == sizeof(uint8_t),
               "class IDs must remain compact");
_Static_assert(sizeof(nalloc_extent_id) == sizeof(uint16_t),
               "extent IDs must remain compact");
_Static_assert(sizeof(nalloc_large_zone_id) == sizeof(uint8_t),
               "large-zone IDs must remain compact");
_Static_assert(sizeof(nalloc_large_group_id) == sizeof(uint16_t),
               "large-group IDs must remain compact");
#endif

#define NALLOC_PAGE_ID_INVALID_VALUE UINT32_MAX
#define NALLOC_CHUNK_ID_INVALID_VALUE UINT32_MAX
#define NALLOC_OWNER_TOKEN_INVALID_VALUE UINT32_MAX
#define NALLOC_SLOT_ID_INVALID_VALUE UINT16_MAX
#define NALLOC_CHUNK_PAGE_ID_INVALID_VALUE UINT16_MAX
#define NALLOC_CLASS_ID_INVALID_VALUE UINT8_MAX
#define NALLOC_EXTENT_ID_INVALID_VALUE UINT16_MAX
#define NALLOC_LARGE_ZONE_ID_INVALID_VALUE UINT8_MAX
#define NALLOC_LARGE_GROUP_ID_INVALID_VALUE UINT16_MAX

static inline nalloc_page_id nalloc_page_id_make(uint32_t value) {
  const nalloc_page_id result = {value};
  return result;
}

static inline nalloc_page_id nalloc_page_id_invalid(void) {
  return nalloc_page_id_make(NALLOC_PAGE_ID_INVALID_VALUE);
}

static inline bool nalloc_page_id_is_valid(nalloc_page_id id) {
  return id.value != NALLOC_PAGE_ID_INVALID_VALUE;
}

static inline bool nalloc_page_id_equal(nalloc_page_id left,
                                        nalloc_page_id right) {
  return left.value == right.value;
}

static inline nalloc_active_ref nalloc_active_ref_exhausted(void) {
  const nalloc_active_ref result = {0U};
  return result;
}

static inline nalloc_active_ref
nalloc_active_ref_from_page(nalloc_page_id page) {
  const nalloc_active_ref result = {page.value + UINT32_C(1)};
  return result;
}

static inline bool nalloc_active_ref_is_exhausted(nalloc_active_ref ref) {
  return ref.value == 0U;
}

static inline nalloc_page_id
nalloc_active_ref_page_unchecked(nalloc_active_ref ref) {
  return nalloc_page_id_make(ref.value - UINT32_C(1));
}

static inline bool nalloc_active_ref_matches_page(nalloc_active_ref ref,
                                                  nalloc_page_id page) {
  return ref.value == page.value + UINT32_C(1);
}

static inline nalloc_chunk_id nalloc_chunk_id_make(uint32_t value) {
  const nalloc_chunk_id result = {value};
  return result;
}

static inline nalloc_chunk_id nalloc_chunk_id_invalid(void) {
  return nalloc_chunk_id_make(NALLOC_CHUNK_ID_INVALID_VALUE);
}

static inline bool nalloc_chunk_id_is_valid(nalloc_chunk_id id) {
  return id.value != NALLOC_CHUNK_ID_INVALID_VALUE;
}

static inline bool nalloc_chunk_id_equal(nalloc_chunk_id left,
                                         nalloc_chunk_id right) {
  return left.value == right.value;
}

static inline nalloc_owner_token nalloc_owner_token_make(uint32_t value) {
  const nalloc_owner_token result = {value};
  return result;
}

static inline nalloc_owner_token nalloc_owner_token_invalid(void) {
  return nalloc_owner_token_make(NALLOC_OWNER_TOKEN_INVALID_VALUE);
}

static inline bool nalloc_owner_token_is_valid(nalloc_owner_token token) {
  return token.value != NALLOC_OWNER_TOKEN_INVALID_VALUE;
}

static inline bool nalloc_owner_token_equal(nalloc_owner_token left,
                                            nalloc_owner_token right) {
  return left.value == right.value;
}

static inline nalloc_slot_id nalloc_slot_id_make(uint16_t value) {
  const nalloc_slot_id result = {value};
  return result;
}

static inline nalloc_slot_id nalloc_slot_id_invalid(void) {
  return nalloc_slot_id_make(NALLOC_SLOT_ID_INVALID_VALUE);
}

static inline bool nalloc_slot_id_is_valid(nalloc_slot_id id) {
  return id.value != NALLOC_SLOT_ID_INVALID_VALUE;
}

static inline nalloc_chunk_page_id nalloc_chunk_page_id_make(uint16_t value) {
  const nalloc_chunk_page_id result = {value};
  return result;
}

static inline nalloc_chunk_page_id nalloc_chunk_page_id_invalid(void) {
  return nalloc_chunk_page_id_make(NALLOC_CHUNK_PAGE_ID_INVALID_VALUE);
}

static inline bool nalloc_chunk_page_id_is_valid(nalloc_chunk_page_id id) {
  return id.value != NALLOC_CHUNK_PAGE_ID_INVALID_VALUE;
}

static inline nalloc_class_id nalloc_class_id_make(uint8_t value) {
  const nalloc_class_id result = {value};
  return result;
}

static inline nalloc_class_id nalloc_class_id_invalid(void) {
  return nalloc_class_id_make(NALLOC_CLASS_ID_INVALID_VALUE);
}

static inline bool nalloc_class_id_is_valid(nalloc_class_id id) {
  return id.value != NALLOC_CLASS_ID_INVALID_VALUE;
}

static inline nalloc_extent_id nalloc_extent_id_make(uint16_t value) {
  const nalloc_extent_id result = {value};
  return result;
}

static inline nalloc_extent_id nalloc_extent_id_invalid(void) {
  return nalloc_extent_id_make(NALLOC_EXTENT_ID_INVALID_VALUE);
}

static inline bool nalloc_extent_id_is_valid(nalloc_extent_id id) {
  return id.value != NALLOC_EXTENT_ID_INVALID_VALUE;
}

static inline nalloc_large_zone_id nalloc_large_zone_id_make(uint8_t value) {
  const nalloc_large_zone_id result = {value};
  return result;
}

static inline nalloc_large_zone_id nalloc_large_zone_id_invalid(void) {
  return nalloc_large_zone_id_make(NALLOC_LARGE_ZONE_ID_INVALID_VALUE);
}

static inline bool nalloc_large_zone_id_is_valid(nalloc_large_zone_id id) {
  return id.value != NALLOC_LARGE_ZONE_ID_INVALID_VALUE;
}

static inline nalloc_large_group_id nalloc_large_group_id_make(uint16_t value) {
  const nalloc_large_group_id result = {value};
  return result;
}

static inline nalloc_large_group_id nalloc_large_group_id_invalid(void) {
  return nalloc_large_group_id_make(NALLOC_LARGE_GROUP_ID_INVALID_VALUE);
}

static inline bool nalloc_large_group_id_is_valid(nalloc_large_group_id id) {
  return id.value != NALLOC_LARGE_GROUP_ID_INVALID_VALUE;
}

#endif
