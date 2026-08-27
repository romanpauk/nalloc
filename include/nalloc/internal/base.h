#ifndef NALLOC_INTERNAL_BASE_H
#define NALLOC_INTERNAL_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#define NALLOC_ALIGNAS(bytes) __declspec(align(bytes))
#define NALLOC_ALWAYS_INLINE __forceinline
#define NALLOC_NOINLINE __declspec(noinline)
#define NALLOC_COLD
#define NALLOC_LIKELY(condition) (condition)
#elif defined(__GNUC__) || defined(__clang__)
#if defined(__cplusplus)
#define NALLOC_ALIGNAS(bytes) alignas(bytes)
#else
#define NALLOC_ALIGNAS(bytes) _Alignas(bytes)
#endif
#define NALLOC_ALWAYS_INLINE inline __attribute__((always_inline))
#define NALLOC_NOINLINE __attribute__((noinline))
#define NALLOC_COLD __attribute__((cold))
#define NALLOC_LIKELY(condition) __builtin_expect(!!(condition), 1)
#else
#if defined(__cplusplus)
#define NALLOC_ALIGNAS(bytes) alignas(bytes)
#else
#define NALLOC_ALIGNAS(bytes) _Alignas(bytes)
#endif
#define NALLOC_ALWAYS_INLINE inline
#define NALLOC_NOINLINE
#define NALLOC_COLD
#define NALLOC_LIKELY(condition) (condition)
#endif

#define NALLOC_CACHE_LINE_BYTES ((size_t)UINT32_C(64))
#define NALLOC_CHUNK_PAGE_SHIFT UINT32_C(9)
#define NALLOC_CHUNK_PAGES (UINT32_C(1) << NALLOC_CHUNK_PAGE_SHIFT)
#define NALLOC_DESCRIPTOR_BYTES ((size_t)UINT32_C(8))

static inline bool nalloc_size_is_power_of_two(size_t value) {
  return value != 0U && (value & (value - 1U)) == 0U;
}

static inline bool nalloc_size_add_checked(size_t left, size_t right,
                                           size_t *result) {
  if (result == NULL || left > SIZE_MAX - right) {
    return false;
  }
  *result = left + right;
  return true;
}

static inline bool nalloc_size_multiply_checked(size_t left, size_t right,
                                                size_t *result) {
  if (result == NULL || (left != 0U && right > SIZE_MAX / left)) {
    return false;
  }
  *result = left * right;
  return true;
}

static inline bool nalloc_size_align_up_checked(size_t value, size_t alignment,
                                                size_t *result) {
  size_t with_slack = 0U;
  if (!nalloc_size_is_power_of_two(alignment) ||
      !nalloc_size_add_checked(value, alignment - 1U, &with_slack) ||
      result == NULL) {
    return false;
  }
  *result = with_slack & ~(alignment - 1U);
  return true;
}

static inline bool nalloc_uintptr_add_checked(uintptr_t left, uintptr_t right,
                                              uintptr_t *result) {
  if (result == NULL || left > UINTPTR_MAX - right) {
    return false;
  }
  *result = left + right;
  return true;
}

static inline bool nalloc_uintptr_multiply_checked(uintptr_t left,
                                                   uintptr_t right,
                                                   uintptr_t *result) {
  if (result == NULL || (left != 0U && right > UINTPTR_MAX / left)) {
    return false;
  }
  *result = left * right;
  return true;
}

// Value and alignment deliberately use their standard address/size types.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
static inline bool nalloc_uintptr_align_up_checked(uintptr_t value,
                                                   size_t alignment,
                                                   uintptr_t *result) {
  if (alignment > UINTPTR_MAX || !nalloc_size_is_power_of_two(alignment)) {
    return false;
  }
  const uintptr_t mask = (uintptr_t)alignment - (uintptr_t)1U;
  uintptr_t with_slack = 0U;
  if (!nalloc_uintptr_add_checked(value, mask, &with_slack) || result == NULL) {
    return false;
  }
  *result = with_slack & ~mask;
  return true;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

static inline bool nalloc_uintptr_range_end_checked(uintptr_t begin,
                                                    size_t bytes,
                                                    uintptr_t *end) {
  if (bytes > UINTPTR_MAX) {
    return false;
  }
  return nalloc_uintptr_add_checked(begin, (uintptr_t)bytes, end);
}

static inline bool nalloc_uintptr_ranges_overlap(uintptr_t first_begin,
                                                 uintptr_t first_end,
                                                 uintptr_t second_begin,
                                                 uintptr_t second_end) {
  return first_begin < second_end && second_begin < first_end;
}

static inline bool nalloc_page_shift_from_size(size_t page_size,
                                               unsigned int *page_shift) {
  if (page_shift == NULL || !nalloc_size_is_power_of_two(page_size)) {
    return false;
  }
  unsigned int shift = 0U;
  size_t remaining = page_size;
  while (remaining > 1U) {
    remaining >>= 1U;
    ++shift;
  }
  *page_shift = shift;
  return true;
}

#endif
