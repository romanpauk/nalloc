#include "range.h"

#include <stdbool.h>
#include <stddef.h>

_Static_assert(sizeof(uint64_t) == 8, "64-bit bitmap words required");
_Static_assert(sizeof(_Atomic uint64_t) == 8, "compact atomics required");
_Static_assert(sizeof(na_span) == 32, "64-bit span layout required");

static uint64_t mask(uint32_t count) { return UINT64_MAX >> (64U - count); }

static uint32_t part(uint32_t first, uint32_t count) {
  uint32_t room = 64U - first % 64U;
  return count < room ? count : room;
}

static void mark(na_span *span, uint32_t first, uint32_t count, bool used) {
  if (count == 1) {
    uint64_t bits = UINT64_C(1) << (first % 64U);
    uint64_t *word = &span->used[first / 64U];
    *word = used ? *word | bits : *word & ~bits;
    return;
  }
  while (count != 0) {
    uint32_t n = part(first, count);
    uint64_t bits = mask(n) << (first % 64U);
    uint64_t *word = &span->used[first / 64U];
    *word = used ? *word | bits : *word & ~bits;
    first += n;
    count -= n;
  }
}

static uint64_t free_bits(na_span *span) {
  uint32_t last = (span->capacity - 1U) / 64U;
  while (span->hint <= last) {
    uint64_t bits = ~span->used[span->hint];
    if (bits != 0) {
      return bits;
    }
    ++span->hint;
  }
  return 0;
}

uint32_t na_find(const uint64_t *used, uint32_t capacity, uint32_t count,
                 uint32_t alignment, uint32_t first, uint32_t origin) {
  uint32_t padding = (0U - first - origin) & (alignment - 1U);
  if (padding > capacity - first) {
    return capacity;
  }
  first += padding;
  while (count <= capacity - first) {
    uint32_t offset = first;
    uint32_t left = count;
    while (left != 0) {
      uint32_t n = part(offset, left);
      uint64_t busy = used[offset / 64U] & (mask(n) << (offset % 64U));
      if (busy != 0) {
        /* Every candidate through the last occupied unit would overlap it. */
        first = (offset / 64U) * 64U + 64U - (uint32_t)__builtin_clzll(busy);
        uint32_t padding = (0U - first - origin) & (alignment - 1U);
        if (padding > capacity - first) {
          return capacity;
        }
        first += padding;
        break;
      }
      offset += n;
      left -= n;
    }
    if (left == 0) {
      return first;
    }
  }
  return capacity;
}

static uint32_t take_run(na_span *span, uint32_t count, uint32_t alignment,
                         uint32_t origin) {
  if (count == 0 || count > span->capacity || alignment == 0 ||
      (alignment & (alignment - 1U)) != 0 ||
      (span->length == NULL && count != 1)) {
    return span->capacity;
  }
  uint64_t bits = free_bits(span);
  if (bits == 0) {
    return span->capacity;
  }
  uint32_t first = span->hint * 64U + (uint32_t)__builtin_ctzll(bits);
  if (first < span->capacity) {
    first =
        na_find(span->used, span->capacity, count, alignment, first, origin);
  }
  if (first < span->capacity) {
    mark(span, first, count, true);
    if (span->length != NULL) {
      span->length[first] = count;
    }
  }
  return first < span->capacity ? first : span->capacity;
}

uint32_t na_take(na_span *span, uint32_t count, uint32_t alignment,
                 uint32_t origin) {
  if (count != 1 || alignment != 1 || span->capacity == 0) {
    return take_run(span, count, alignment, origin);
  }
  uint64_t bits = free_bits(span);
  if (bits == 0) {
    return span->capacity;
  }
  uint32_t first = span->hint * 64U + (uint32_t)__builtin_ctzll(bits);
  if (first >= span->capacity) {
    return span->capacity;
  }
  span->used[span->hint] = ~(bits & (bits - 1U));
  if (span->length != NULL) {
    span->length[first] = 1;
  }
  return first;
}

void na_give(na_span *span, uint32_t first) {
  mark(span, first, span->length == NULL ? 1U : span->length[first], false);
  if (first / 64U < span->hint) {
    span->hint = first / 64U;
  }
}

void na_post(const na_span *span, uint32_t first) {
  /* This RMW is the remote thread's LAST access to this allocation's metadata.
   * Used bits stay set until the owner acquires the return and expands it. */
  atomic_fetch_or_explicit(&span->returned[first / 64U],
                           UINT64_C(1) << (first % 64U), memory_order_release);
}

uint32_t na_collect(na_span *span) {
  uint32_t count = 0;
  uint32_t words = span->capacity / 64U + (span->capacity % 64U != 0);
  for (uint32_t word = 0; word < words; ++word) {
    uint64_t bits = atomic_exchange_explicit(&span->returned[word], 0,
                                             memory_order_acquire);
    while (bits != 0) {
      na_give(span, word * 64U + (uint32_t)__builtin_ctzll(bits));
      bits &= bits - 1U;
      ++count;
    }
  }
  return count;
}

uint32_t na_reserve(_Atomic uint64_t *word, uint32_t count, uint32_t alignment,
                    uint64_t allowed) {
  if (count == 0 || count > 64 || alignment == 0 || alignment > 64 ||
      (alignment & (alignment - 1U)) != 0) {
    return 64;
  }
  uint64_t used = atomic_load_explicit(word, memory_order_relaxed);
  while ((used | ~allowed) != UINT64_MAX) {
    uint64_t busy = used | ~allowed;
    uint32_t bit = na_find(&busy, 64, count, alignment,
                           (uint32_t)__builtin_ctzll(~busy), 0);
    if (bit == 64) {
      break;
    }
    if (atomic_compare_exchange_weak_explicit(
            word, &used, used | (mask(count) << bit), memory_order_acquire,
            memory_order_relaxed)) {
      return bit;
    }
  }
  return 64;
}
