#ifndef NALLOC_INTERNAL_BITS_H
#define NALLOC_INTERNAL_BITS_H

#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

/* The trailing-zero helpers require a nonzero input. */
static inline unsigned int nalloc_u64_trailing_zeroes(uint64_t value) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_ctzll(value);
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
  unsigned long result = 0U;
  (void)_BitScanForward64(&result, value);
  return (unsigned int)result;
#else
  unsigned int result = 0U;
  while ((value & UINT64_C(1)) == 0U) {
    value >>= 1U;
    ++result;
  }
  return result;
#endif
}

static inline unsigned int nalloc_u64_population_count(uint64_t value) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_popcountll(value);
#else
  unsigned int result = 0U;
  while (value != 0U) {
    value &= value - UINT64_C(1);
    ++result;
  }
  return result;
#endif
}

/* The leading-zero helper requires a nonzero input. */
static inline unsigned int nalloc_u64_leading_zeroes(uint64_t value) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_clzll(value);
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
  unsigned long result = 0U;
  (void)_BitScanReverse64(&result, value);
  return 63U - (unsigned int)result;
#else
  unsigned int result = 0U;
  uint64_t bit = UINT64_C(1) << 63U;
  while ((value & bit) == 0U) {
    bit >>= 1U;
    ++result;
  }
  return result;
#endif
}

static inline uint64_t nalloc_u64_low_bits(unsigned int bit_count) {
  return bit_count >= 64U ? UINT64_MAX
                          : (UINT64_C(1) << bit_count) - UINT64_C(1);
}

/* Requires a nonzero input. */
static inline unsigned int nalloc_size_floor_log2(size_t value) {
#if defined(__GNUC__) || defined(__clang__)
#if SIZE_MAX == UINT64_MAX
  return 63U - (unsigned int)__builtin_clzll((unsigned long long)value);
#elif SIZE_MAX == UINT32_MAX
  return 31U - (unsigned int)__builtin_clz((unsigned int)value);
#else
#error "nalloc requires a 32-bit or 64-bit size_t"
#endif
#elif defined(_MSC_VER) && SIZE_MAX == UINT64_MAX
  unsigned long result = 0U;
  (void)_BitScanReverse64(&result, (uint64_t)value);
  return (unsigned int)result;
#elif defined(_MSC_VER) && SIZE_MAX == UINT32_MAX
  unsigned long result = 0U;
  (void)_BitScanReverse(&result, (uint32_t)value);
  return (unsigned int)result;
#else
  unsigned int result = 0U;
  while (value > 1U) {
    value >>= 1U;
    ++result;
  }
  return result;
#endif
}

#endif
