#include "range.h"

#include <stdbool.h>
#include <stddef.h>

_Static_assert(sizeof(uint64_t) == 8, "64-bit bitmap words required");
_Static_assert(sizeof(_Atomic uint64_t) == 8, "compact atomics required");
_Static_assert(sizeof(na_span) == 32, "64-bit span layout required");

static uint64_t mask(uint32_t count) { return UINT64_MAX >> (64U - count); }

static bool summarized(const na_span *span) {
  return span->length == NULL && span->capacity <= 4096;
}

static bool inline_fixed(const na_span *span) {
  return span->length == NULL && span->capacity - 1U < 64;
}

void na_span_init(na_span *span, uint64_t *used) {
  span->hint = 0;
  span->window = 0;
  if (summarized(span) && span->capacity != 0) {
    span->hint = span->capacity <= 64 ? mask(span->capacity) : UINT64_MAX;
    if (span->capacity > 64 && span->capacity % 64U != 0) {
      used[span->capacity / 64U] = ~mask(span->capacity % 64U);
    }
  }
}

static uint32_t take_bit(uint64_t *used, uint32_t word, uint64_t bits) {
  used[word] = ~(bits & (bits - 1U));
  return word * 64U + (uint32_t)__builtin_ctzll(bits);
}

bool na_empty(const na_span *span, const uint64_t *used) {
  if (inline_fixed(span)) {
    return span->hint == mask(span->capacity);
  }
  uint32_t words = span->capacity / 64U;
  for (uint32_t word = 0; word < words; ++word) {
    if (used[word] != 0) {
      return false;
    }
  }
  uint32_t tail = span->capacity % 64U;
  return tail == 0 || (used[words] & mask(tail)) == 0;
}

/* The current word is exhausted: move to another word with a free slot. Only
 * wide spans have others. */
bool na_refill_fixed(na_span *span, uint64_t *used) {
  uint32_t words = (span->capacity + 63U) / 64U;
  for (uint32_t word = 0; span->capacity > 64 && word < words; ++word) {
    if (used[word] != UINT64_MAX) {
      span->window = word;
      span->hint = ~used[word];
      return true;
    }
  }
  return false;
}

/* Wide spans write through: used stays exact and hint caches its window. */
uint32_t na_take_fixed(na_span *span, uint64_t *used) {
  uint64_t bits = span->hint;
  if (bits == 0) {
    return span->capacity;
  }
  uint32_t window = span->window;
  span->hint = bits & (bits - 1U);
  if (span->capacity > 64) {
    used[window] = ~span->hint;
  }
  return window * 64U + (uint32_t)__builtin_ctzll(bits);
}

static uint32_t part(uint32_t first, uint32_t count) {
  uint32_t room = 64U - first % 64U;
  return count < room ? count : room;
}

static void mark_bit(uint64_t *word, uint32_t first, bool set) {
  uint64_t bits = UINT64_C(1) << (first % 64U);
  *word = set ? *word | bits : *word & ~bits;
}

void na_give_fixed(na_span *span, uint64_t *used, uint32_t first) {
  if (span->capacity <= 64) {
    mark_bit(&span->hint, first, true);
    return;
  }
  uint32_t word = first / 64U;
  mark_bit(&used[word], first, false);
  if (span->hint == 0) {
    span->window = word;
    span->hint = ~used[word];
  } else {
    span->hint |=
        (UINT64_C(1) << (first % 64U)) & -(uint64_t)(word == span->window);
  }
}

static void mark(uint64_t *used, uint32_t first, uint32_t count,
                 bool occupied) {
  if (count == 1) {
    mark_bit(&used[first / 64U], first, occupied);
    return;
  }
  while (count != 0) {
    uint32_t n = part(first, count);
    uint64_t bits = mask(n) << (first % 64U);
    uint64_t *word = &used[first / 64U];
    *word = occupied ? *word | bits : *word & ~bits;
    first += n;
    count -= n;
  }
}

static uint64_t free_bits(na_span *span, uint64_t *used) {
  uint32_t last = (span->capacity - 1U) / 64U;
  while (span->hint <= last) {
    uint64_t bits = ~used[span->hint];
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

static uint32_t take_run(na_span *span, uint64_t *used, uint32_t count,
                         uint32_t alignment, uint32_t origin) {
  if (count == 0 || count > span->capacity || alignment == 0 ||
      (alignment & (alignment - 1U)) != 0 ||
      (span->length == NULL && count != 1)) {
    return span->capacity;
  }
  uint32_t first;
  if (inline_fixed(span)) {
    uint64_t busy = ~span->hint;
    first = na_find(&busy, span->capacity, count, alignment, 0, origin);
    if (first < span->capacity) {
      mark_bit(&span->hint, first, false);
    }
    return first;
  }
  if (summarized(span)) {
    /* Aligned wide fixed slot: search all words, then reload the window. */
    first = na_find(used, span->capacity, 1, alignment, 0, origin);
    if (first < span->capacity) {
      mark_bit(&used[first / 64U], first, true);
    }
    span->hint = ~used[span->window];
    return first;
  } else {
    uint64_t bits = free_bits(span, used);
    if (bits == 0) {
      return span->capacity;
    }
    first = (uint32_t)span->hint * 64U + (uint32_t)__builtin_ctzll(bits);
    /* Claim the first candidate directly when its whole run fits this word. */
    if (alignment == 1 && first < span->capacity &&
        count <= span->capacity - first && count <= 64U - first % 64U) {
      uint64_t run = mask(count) << (first % 64U);
      if ((bits & run) == run) {
        used[span->hint] |= run;
        /* Unaligned fixed requests use na_take's single-slot path. */
        span->length[first] = count;
        return first;
      }
    }
  }
  if (first < span->capacity) {
    first = na_find(used, span->capacity, count, alignment, first, origin);
  }
  if (first < span->capacity) {
    mark(used, first, count, true);
    if (span->length != NULL) {
      span->length[first] = count;
    }
  }
  return first < span->capacity ? first : span->capacity;
}

uint32_t na_take(na_span *span, uint64_t *used, uint32_t count,
                 uint32_t alignment, uint32_t origin) {
  if (count != 1 || alignment != 1 || span->capacity == 0) {
    return take_run(span, used, count, alignment, origin);
  }
  if (summarized(span)) {
    if (span->hint == 0 && !na_refill_fixed(span, used)) {
      return span->capacity;
    }
    return na_take_fixed(span, used);
  }
  uint64_t bits = free_bits(span, used);
  if (bits == 0) {
    return span->capacity;
  }
  uint32_t first = (uint32_t)span->hint * 64U + (uint32_t)__builtin_ctzll(bits);
  if (first >= span->capacity) {
    return span->capacity;
  }
  (void)take_bit(used, (uint32_t)span->hint, bits);
  if (span->length != NULL) {
    span->length[first] = 1;
  }
  return first;
}

void na_give(na_span *span, uint64_t *used, uint32_t first) {
  if (summarized(span)) {
    na_give_fixed(span, used, first);
    return;
  }
  mark(used, first, span->length == NULL ? 1U : span->length[first], false);
  if (first / 64U < span->hint) {
    span->hint = first / 64U;
  }
}

void na_post(const na_span *span, uint32_t first) {
  /* This RMW is the remote thread's LAST access to this allocation's metadata.
   * Slots stay occupied until the owner acquires the return and expands it. */
  atomic_fetch_or_explicit(&span->returned[first / 64U],
                           UINT64_C(1) << (first % 64U), memory_order_release);
}

uint32_t na_collect(na_span *span, uint64_t *used) {
  uint32_t count = 0;
  uint32_t words = span->capacity / 64U + (span->capacity % 64U != 0);
  for (uint32_t word = 0; word < words; ++word) {
    /* A later post stays occupied until the next collection acquires it. */
    if (atomic_load_explicit(&span->returned[word], memory_order_relaxed) ==
        0) {
      continue;
    }
    uint64_t bits = atomic_exchange_explicit(&span->returned[word], 0,
                                             memory_order_acquire);
    if (inline_fixed(span)) {
      span->hint |= bits;
      count += (uint32_t)__builtin_popcountll(bits);
      continue;
    }
    while (bits != 0) {
      na_give(span, used, word * 64U + (uint32_t)__builtin_ctzll(bits));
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
