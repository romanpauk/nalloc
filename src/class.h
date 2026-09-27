#ifndef NALLOC_CLASS_H
#define NALLOC_CLASS_H
#include "internal.h"

static inline uint32_t class_size(unsigned c) {
  return c < 8 ? (c + 1) * 16 : (5U + c % 4) << (c / 4 + 3);
}

/* Big strides are a cache line longer than their size, which is a multiple of
 * 1 KiB: slots one stride apart then start on different cache sets, and the
 * same offset in many equal objects, walked in turn, does not evict itself. */
static inline uint32_t class_stride(unsigned c) {
  return class_size(c) < BIG ? class_size(c) : class_size(c) + 64;
}

/* A class's recycled slots start at 64, or 64 KiB of them for larger strides,
 * and double, up to DEEP below BIG strides and 64 from there, each time frees
 * overflow them after they ran out. */
static uint32_t class_room(unsigned c) {
  uint32_t r = 65536 / class_size(c);
  return class_size(c) <= 4096 ? 64 : r ? r : 1;
}

/* Classes of requests up to 1 KiB by (n + 15) / 16: every class boundary there
 * is a multiple of 16. */
static const uint8_t class_small[65] = {
    0,  0,  1,  2,  3,  4,  5,  6,  7,  8,  8,  9,  9,  10, 10, 11, 11,
    12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 16,
    16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 17, 17, 17, 18, 18,
    18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19};

/* The class of a request above 128 bytes. On x86 bsr keeps its destination for
 * a zero source, so it waits for whatever that register held, often the result
 * of the previous call: it starts from a cleared register instead. */
static inline unsigned class_of(size_t n) {
  size_t top = 0;
#if defined(__x86_64__)
  __asm__("bsr %1, %0" : "+r"(top) : "r"(n - 1));
#else
  top = 63U - (unsigned)__builtin_clzll(n - 1);
#endif
  unsigned shift = (unsigned)top - 2U;
  return 4 * shift + (unsigned)((n - 1) >> shift) - 16;
}

/* ceil(2^32 / stride) of the classes below BIG: for offsets within a block the
 * product, shifted down by 32, is the exact quotient. */
static const uint32_t class_inverse[CLASSES] = {
    268435456, 134217728, 89478486, 67108864, 53687092, 44739243, 38347923,
    33554432,  26843546,  22369622, 19173962, 16777216, 13421773, 11184811,
    9586981,   8388608,   6710887,  5592406,  4793491};
#endif
