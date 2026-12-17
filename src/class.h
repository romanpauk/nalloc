//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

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

/* A class's recycled slots to begin with: ROW, or as many as fit in ROWBYTES,
 * at least one; and the most a class below BIG deepens to, DEEPEST or as many
 * as fit in ROWBYTES. */
static uint32_t class_room(unsigned c) {
  uint32_t r = ROWBYTES / class_size(c);
  return r > ROW ? ROW : r ? r : 1;
}

static uint32_t class_most(unsigned c) {
  uint32_t r = ROWBYTES / class_size(c);
  return class_size(c) >= BIG ? class_room(c) : r > DEEPEST ? DEEPEST : r;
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

/* ceil(2^48 / stride) of each class: for offsets within a span the product,
 * shifted down by 48, is the exact quotient. */
static const uint64_t class_inverse[CLASSES] = {
    17592186044416, 8796093022208, 5864062014806, 4398046511104, 3518437208884,
    2932031007403,  2513169434917, 2199023255552, 1759218604442, 1466015503702,
    1256584717459,  1099511627776, 879609302221,  733007751851,  628292358730,
    549755813888,   439804651111,  366503875926,  314146179365,  258708618301,
    209430786244,   175921860445,  151656776245,  133274136701,  107269427101,
    89756051248,    77158710722,   67662254017,   54296870508,   45340685682,
    38920765585,    34093383808,   27317059076,   22787805758,   19546873383,
    17113021444,    13701079474,   11423497432,   9795203811,    8573190081,
    6861227007,     5719176218,    4903061886,    4290777085,    3433291578,
    2861448609,     2452898222,    2146435584,    1717316092,    1431189884,
    1226791217,     1073479744,    858825720,     715711394,     613481171,
    536805384,
};
#endif
