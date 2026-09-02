#ifndef NALLOC_INTERNAL_ALLOCATION_POLICY_H
#define NALLOC_INTERNAL_ALLOCATION_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/base.h"
#include "nalloc/internal/extent_class.h"
#include "nalloc/internal/generated/allocation_policy.h"
#include "nalloc/internal/size_class.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t nalloc_allocation_regime;

#define NALLOC_ALLOCATION_INVALID UINT8_C(0)
#define NALLOC_ALLOCATION_SMALL UINT8_C(1)
#define NALLOC_ALLOCATION_MEDIUM UINT8_C(2)
#define NALLOC_ALLOCATION_LARGE UINT8_C(3)

typedef uint8_t nalloc_allocation_policy_id;

#define NALLOC_ALLOCATION_POLICY_MEDIUM_256K UINT8_C(0)
#define NALLOC_ALLOCATION_POLICY_MEDIUM_1M UINT8_C(1)
#define NALLOC_ALLOCATION_POLICY_DEFAULT NALLOC_ALLOCATION_POLICY_DEFAULT_ID

typedef struct {
  uint16_t medium_max_pages;
} nalloc_allocation_policy_record;

typedef struct {
  uint32_t page_count;
  nalloc_class_id size_class;
  nalloc_allocation_regime regime;
  uint16_t reserved;
} nalloc_allocation_route;

#if defined(__cplusplus)
static_assert(sizeof(nalloc_allocation_policy_record) ==
              NALLOC_ALLOCATION_POLICY_RECORD_BYTES);
static_assert(sizeof(nalloc_allocation_route) == 8U);
static_assert(NALLOC_ALLOCATION_POLICY_PAGE_BYTES ==
              NALLOC_SIZE_CLASS_PAGE_BYTES);
static_assert(NALLOC_ALLOCATION_POLICY_PAGE_SHIFT ==
              NALLOC_SIZE_CLASS_PAGE_SHIFT);
static_assert(NALLOC_ALLOCATION_POLICY_SMALL_ALIGNMENT ==
              NALLOC_SIZE_CLASS_MIN_ALIGNMENT);
static_assert(NALLOC_ALLOCATION_POLICY_MAX_ALIGNMENT ==
              NALLOC_ALLOCATION_POLICY_PAGE_BYTES);
static_assert(NALLOC_ALLOCATION_POLICY_DEFAULT_MEDIUM_MAX_BYTES %
                  NALLOC_ALLOCATION_POLICY_PAGE_BYTES ==
              0U);
#else
_Static_assert(sizeof(nalloc_allocation_policy_record) ==
                   NALLOC_ALLOCATION_POLICY_RECORD_BYTES,
               "allocation-policy records must remain compact");
_Static_assert(sizeof(nalloc_allocation_route) == 8U,
               "allocation routes must remain compact values");
_Static_assert(NALLOC_ALLOCATION_POLICY_PAGE_BYTES ==
                   NALLOC_SIZE_CLASS_PAGE_BYTES,
               "allocation policy and slab pages must agree");
_Static_assert(NALLOC_ALLOCATION_POLICY_PAGE_SHIFT ==
                   NALLOC_SIZE_CLASS_PAGE_SHIFT,
               "allocation policy and slab shifts must agree");
_Static_assert(NALLOC_ALLOCATION_POLICY_SMALL_ALIGNMENT ==
                   NALLOC_SIZE_CLASS_MIN_ALIGNMENT,
               "allocation policy and slab alignment must agree");
_Static_assert(NALLOC_ALLOCATION_POLICY_MAX_ALIGNMENT ==
                   NALLOC_ALLOCATION_POLICY_PAGE_BYTES,
               "slab and medium alignment ends at one native page");
_Static_assert(NALLOC_ALLOCATION_POLICY_DEFAULT_MEDIUM_MAX_BYTES %
                       NALLOC_ALLOCATION_POLICY_PAGE_BYTES ==
                   0U,
               "the default medium limit contains complete native pages");
#endif

#if defined(__cplusplus)
static_assert(NALLOC_ALLOCATION_POLICY_DEFAULT ==
              NALLOC_ALLOCATION_POLICY_MEDIUM_1M);
#else
_Static_assert(NALLOC_ALLOCATION_POLICY_DEFAULT ==
                   NALLOC_ALLOCATION_POLICY_MEDIUM_1M,
               "the measured default medium ceiling is 1 MiB");
#endif

extern const nalloc_allocation_policy_record
    nalloc_allocation_policy_records[NALLOC_ALLOCATION_POLICY_COUNT];

static inline const nalloc_allocation_policy_record *
nalloc_allocation_policy_record_for(nalloc_allocation_policy_id policy) {
  return &nalloc_allocation_policy_records[policy];
}

static inline const nalloc_allocation_policy_record *
nalloc_allocation_policy_default(void) {
  return nalloc_allocation_policy_record_for(NALLOC_ALLOCATION_POLICY_DEFAULT);
}

static inline size_t nalloc_allocation_policy_medium_limit(
    const nalloc_allocation_policy_record *policy) {
  return (size_t)policy->medium_max_pages
         << NALLOC_ALLOCATION_POLICY_PAGE_SHIFT;
}

/* Requires a canonical policy, nonzero size through the generated production
 * ceiling, and power-of-two alignment through that ceiling. These bounds prove
 * every rounding addition and the uint32_t page-count narrowing below. */
static inline nalloc_allocation_route
nalloc_allocation_policy_route(const nalloc_allocation_policy_record *policy,
                               size_t size, size_t alignment) {
  if (size <= NALLOC_SIZE_CLASS_SMALL_LIMIT &&
      alignment <= NALLOC_ALLOCATION_POLICY_MAX_ALIGNMENT) {
    const size_t effective_alignment =
        alignment < NALLOC_ALLOCATION_POLICY_SMALL_ALIGNMENT
            ? NALLOC_ALLOCATION_POLICY_SMALL_ALIGNMENT
            : alignment;
    const size_t aligned_size =
        (size + effective_alignment - 1U) & ~(effective_alignment - 1U);
    if (aligned_size <= NALLOC_SIZE_CLASS_SMALL_LIMIT) {
      const nalloc_allocation_route route = {
          0U, nalloc_size_class_map_small(aligned_size),
          NALLOC_ALLOCATION_SMALL, 0U};
      return route;
    }
  }
  if (alignment <= NALLOC_ALLOCATION_POLICY_MAX_ALIGNMENT &&
      size <= nalloc_allocation_policy_medium_limit(policy)) {
    const size_t page_count =
        (size + NALLOC_ALLOCATION_POLICY_PAGE_BYTES - 1U) >>
        NALLOC_ALLOCATION_POLICY_PAGE_SHIFT;
    const nalloc_allocation_route route = {(uint32_t)page_count,
                                           nalloc_class_id_invalid(),
                                           NALLOC_ALLOCATION_MEDIUM, 0U};
    return route;
  }
  const size_t page_count =
      ((size - 1U) >> NALLOC_ALLOCATION_POLICY_PAGE_SHIFT) + 1U;
  const nalloc_allocation_route route = {(uint32_t)page_count,
                                         nalloc_class_id_invalid(),
                                         NALLOC_ALLOCATION_LARGE, 0U};
  return route;
}

/* The caller already selected one canonical small class. */
static inline nalloc_allocation_route
nalloc_allocation_policy_route_small(nalloc_class_id size_class) {
  const nalloc_allocation_route route = {0U, size_class,
                                         NALLOC_ALLOCATION_SMALL, 0U};
  return route;
}

/* The caller already rounded a non-small request to native pages and selected
 * a canonical medium-page ceiling. */
static inline nalloc_allocation_route
nalloc_allocation_policy_route_pages(uint32_t page_count,
                                     uint32_t medium_max_pages) {
  const nalloc_allocation_regime regime =
      page_count <= medium_max_pages
          ? (nalloc_allocation_regime)NALLOC_ALLOCATION_MEDIUM
          : (nalloc_allocation_regime)NALLOC_ALLOCATION_LARGE;
  const nalloc_allocation_route route = {page_count, nalloc_class_id_invalid(),
                                         regime, 0U};
  return route;
}

NALLOC_NOINLINE NALLOC_COLD const nalloc_allocation_policy_record *
nalloc_allocation_policy_try_record(nalloc_allocation_policy_id policy);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_allocation_policy_record_is_canonical(
    const nalloc_allocation_policy_record *policy);
NALLOC_NOINLINE NALLOC_COLD nalloc_allocation_route
nalloc_allocation_policy_try_route(
    const nalloc_allocation_policy_record *policy, size_t page_size,
    size_t size, size_t alignment);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
