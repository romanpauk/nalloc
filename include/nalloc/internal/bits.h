#ifndef NALLOC_INTERNAL_BITS_H
#define NALLOC_INTERNAL_BITS_H

#include <stdint.h>

/* The trailing-zero helpers require a nonzero input. */
static inline unsigned int nalloc_u64_trailing_zeroes(uint64_t value) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_ctzll(value);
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

static inline uint64_t nalloc_u64_low_bits(unsigned int bit_count) {
  return bit_count >= 64U ? UINT64_MAX
                          : (UINT64_C(1) << bit_count) - UINT64_C(1);
}

#endif
