#include "experiments/bitmaps/bitmap_model.h"

#include <stdatomic.h>
#include <string.h>

typedef struct {
  _Alignas(NALLOC_BITMAP_CACHE_LINE_BYTES) uint64_t
      free_words[NALLOC_BITMAP_MAX_WORDS];
  uint16_t slot_count;
  uint8_t nonempty_word_mask;
  uint8_t word_count;
  uint8_t padding[28];
} local_bitmap_record;

typedef struct {
  _Alignas(NALLOC_BITMAP_CACHE_LINE_BYTES) _Atomic uint64_t
      words[NALLOC_BITMAP_MAX_WORDS];
  uint8_t padding[32];
} packed_remote_bitmap_record;

typedef struct {
  _Alignas(NALLOC_BITMAP_CACHE_LINE_BYTES) _Atomic uint64_t word;
  uint8_t padding[56];
} split_remote_bitmap_word;

typedef struct {
  split_remote_bitmap_word words[NALLOC_BITMAP_MAX_WORDS];
} split_remote_bitmap_record;

struct nalloc_bitmap_context {
  local_bitmap_record local;
  packed_remote_bitmap_record packed_remote;
  split_remote_bitmap_record split_remote;
};

_Static_assert(sizeof(local_bitmap_record) == NALLOC_BITMAP_CACHE_LINE_BYTES,
               "local bitmap record must occupy one cache line");
_Static_assert(sizeof(packed_remote_bitmap_record) ==
                   NALLOC_BITMAP_CACHE_LINE_BYTES,
               "packed remote bitmap record must occupy one cache line");
_Static_assert(sizeof(split_remote_bitmap_word) ==
                   NALLOC_BITMAP_CACHE_LINE_BYTES,
               "each split remote word must occupy one cache line");
_Static_assert(_Alignof(struct nalloc_bitmap_context) ==
                   NALLOC_BITMAP_CACHE_LINE_BYTES,
               "bitmap context must be cache-line aligned");

static struct nalloc_bitmap_context contexts[NALLOC_BITMAP_CONTEXT_COUNT];

static unsigned int trailing_zeroes(uint64_t value) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_ctzll(value);
#else
  unsigned int result = 0;
  while ((value & 1U) == 0U) {
    value >>= 1U;
    ++result;
  }
  return result;
#endif
}

static unsigned int population_count(uint64_t value) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_popcountll(value);
#else
  unsigned int result = 0;
  while (value != 0U) {
    value &= value - 1U;
    ++result;
  }
  return result;
#endif
}

typedef struct {
  nalloc_remote_bitmap_layout layout;
  uint8_t word_index;
} remote_location;

static _Atomic uint64_t *remote_word(nalloc_bitmap_context *context,
                                     remote_location location) {
  if (location.layout == NALLOC_REMOTE_BITMAP_PACKED) {
    return &context->packed_remote.words[location.word_index];
  }
  return &context->split_remote.words[location.word_index].word;
}

static const _Atomic uint64_t *
remote_word_const(const nalloc_bitmap_context *context,
                  remote_location location) {
  if (location.layout == NALLOC_REMOTE_BITMAP_PACKED) {
    return &context->packed_remote.words[location.word_index];
  }
  return &context->split_remote.words[location.word_index].word;
}

nalloc_bitmap_context *nalloc_bitmap_context_get(uint32_t context_id) {
  return context_id < NALLOC_BITMAP_CONTEXT_COUNT ? &contexts[context_id]
                                                  : NULL;
}

bool nalloc_bitmap_reset(nalloc_bitmap_context *context, uint16_t slot_count,
                         bool locally_available) {
  if (context == NULL || slot_count == 0U ||
      slot_count > NALLOC_BITMAP_MAX_SLOTS) {
    return false;
  }
  memset(&context->local, 0, sizeof(context->local));
  context->local.slot_count = slot_count;
  context->local.word_count =
      (uint8_t)((slot_count + NALLOC_BITMAP_WORD_BITS - 1U) /
                NALLOC_BITMAP_WORD_BITS);
  if (locally_available) {
    for (uint8_t word_index = 0; word_index < context->local.word_count;
         ++word_index) {
      const uint32_t remaining =
          (uint32_t)slot_count - (uint32_t)word_index * NALLOC_BITMAP_WORD_BITS;
      const uint32_t valid_bits = remaining < NALLOC_BITMAP_WORD_BITS
                                      ? remaining
                                      : NALLOC_BITMAP_WORD_BITS;
      context->local.free_words[word_index] =
          valid_bits == NALLOC_BITMAP_WORD_BITS
              ? UINT64_MAX
              : (UINT64_C(1) << valid_bits) - 1U;
      context->local.nonempty_word_mask |= (uint8_t)(1U << word_index);
    }
  }
  for (uint8_t word_index = 0; word_index < NALLOC_BITMAP_MAX_WORDS;
       ++word_index) {
    atomic_store_explicit(&context->packed_remote.words[word_index], 0,
                          memory_order_relaxed);
    atomic_store_explicit(&context->split_remote.words[word_index].word, 0,
                          memory_order_relaxed);
  }
  return true;
}

bool nalloc_bitmap_local_allocate(nalloc_bitmap_context *context,
                                  uint16_t *slot) {
  if (context == NULL || slot == NULL ||
      context->local.nonempty_word_mask == 0U) {
    return false;
  }
  const unsigned int word_index =
      trailing_zeroes(context->local.nonempty_word_mask);
  const uint64_t bits = context->local.free_words[word_index];
  const unsigned int bit_index = trailing_zeroes(bits);
  const uint64_t remaining = bits & (bits - 1U);
  context->local.free_words[word_index] = remaining;
  if (remaining == 0U) {
    context->local.nonempty_word_mask &= (uint8_t)~(1U << word_index);
  }
  *slot = (uint16_t)(word_index * NALLOC_BITMAP_WORD_BITS + bit_index);
  return true;
}

bool nalloc_bitmap_local_free(nalloc_bitmap_context *context, uint16_t slot) {
  if (context == NULL || slot >= context->local.slot_count) {
    return false;
  }
  const uint8_t word_index = (uint8_t)(slot / NALLOC_BITMAP_WORD_BITS);
  const unsigned int bit_index = slot % NALLOC_BITMAP_WORD_BITS;
  const uint64_t bit = UINT64_C(1) << bit_index;
  if ((context->local.free_words[word_index] & bit) != 0U) {
    return false;
  }
  context->local.free_words[word_index] |= bit;
  context->local.nonempty_word_mask |= (uint8_t)(1U << word_index);
  return true;
}

bool nalloc_bitmap_remote_return(nalloc_bitmap_context *context, uint16_t slot,
                                 nalloc_remote_bitmap_layout layout) {
  if (context == NULL || slot >= NALLOC_BITMAP_MAX_SLOTS ||
      (layout != NALLOC_REMOTE_BITMAP_PACKED &&
       layout != NALLOC_REMOTE_BITMAP_SPLIT)) {
    return false;
  }
  const uint8_t word_index = (uint8_t)(slot / NALLOC_BITMAP_WORD_BITS);
  const unsigned int bit_index = slot % NALLOC_BITMAP_WORD_BITS;
  const uint64_t bit = UINT64_C(1) << bit_index;
  const uint64_t previous = atomic_fetch_or_explicit(
      remote_word(context, (remote_location){layout, word_index}), bit,
      memory_order_release);
  return (previous & bit) == 0U;
}

void nalloc_bitmap_remote_return_packed_fast(nalloc_bitmap_context *context,
                                             uint16_t slot) {
  const uint8_t word_index = (uint8_t)(slot / NALLOC_BITMAP_WORD_BITS);
  const unsigned int bit_index = slot % NALLOC_BITMAP_WORD_BITS;
  const uint64_t bit = UINT64_C(1) << bit_index;
  (void)atomic_fetch_or_explicit(&context->packed_remote.words[word_index], bit,
                                 memory_order_release);
}

void nalloc_bitmap_remote_return_split_fast(nalloc_bitmap_context *context,
                                            uint16_t slot) {
  const uint8_t word_index = (uint8_t)(slot / NALLOC_BITMAP_WORD_BITS);
  const unsigned int bit_index = slot % NALLOC_BITMAP_WORD_BITS;
  const uint64_t bit = UINT64_C(1) << bit_index;
  (void)atomic_fetch_or_explicit(&context->split_remote.words[word_index].word,
                                 bit, memory_order_release);
}

static bool drain_impl(nalloc_bitmap_context *context,
                       nalloc_remote_bitmap_layout layout,
                       nalloc_bitmap_drain_result *result) {
  if (context == NULL || (layout != NALLOC_REMOTE_BITMAP_PACKED &&
                          layout != NALLOC_REMOTE_BITMAP_SPLIT)) {
    return false;
  }
  if (result != NULL) {
    *result = (nalloc_bitmap_drain_result){0};
  }
  for (uint8_t word_index = 0; word_index < context->local.word_count;
       ++word_index) {
    const uint64_t returned = atomic_exchange_explicit(
        remote_word(context, (remote_location){layout, word_index}), 0,
        memory_order_acquire);
    if (result != NULL) {
      result->words[word_index] = returned;
      result->returned_count =
          (uint16_t)(result->returned_count + population_count(returned));
      if ((context->local.free_words[word_index] & returned) != 0U) {
        result->overlap_with_local = true;
      }
    }
    context->local.free_words[word_index] |= returned;
    if (returned != 0U) {
      context->local.nonempty_word_mask |= (uint8_t)(1U << word_index);
    }
  }
  return true;
}

bool nalloc_bitmap_drain(nalloc_bitmap_context *context,
                         nalloc_remote_bitmap_layout layout,
                         nalloc_bitmap_drain_result *result) {
  return result != NULL && drain_impl(context, layout, result);
}

bool nalloc_bitmap_drain_fast(nalloc_bitmap_context *context,
                              nalloc_remote_bitmap_layout layout) {
  return drain_impl(context, layout, NULL);
}

static void merge_remote_word(nalloc_bitmap_context *context,
                              uint8_t word_index, uint64_t returned) {
  context->local.free_words[word_index] |= returned;
  if (returned != 0U) {
    context->local.nonempty_word_mask |= (uint8_t)(1U << word_index);
  }
}

void nalloc_bitmap_drain_packed_fast(nalloc_bitmap_context *context) {
  for (uint8_t word_index = 0; word_index < context->local.word_count;
       ++word_index) {
    const uint64_t returned = atomic_exchange_explicit(
        &context->packed_remote.words[word_index], 0, memory_order_acquire);
    merge_remote_word(context, word_index, returned);
  }
}

void nalloc_bitmap_drain_split_fast(nalloc_bitmap_context *context) {
  for (uint8_t word_index = 0; word_index < context->local.word_count;
       ++word_index) {
    const uint64_t returned = atomic_exchange_explicit(
        &context->split_remote.words[word_index].word, 0, memory_order_acquire);
    merge_remote_word(context, word_index, returned);
  }
}

uint16_t nalloc_bitmap_local_available(const nalloc_bitmap_context *context) {
  if (context == NULL) {
    return 0;
  }
  uint16_t result = 0;
  for (uint8_t word_index = 0; word_index < context->local.word_count;
       ++word_index) {
    result = (uint16_t)(result + population_count(
                                     context->local.free_words[word_index]));
  }
  return result;
}

uint16_t nalloc_bitmap_remote_pending(const nalloc_bitmap_context *context,
                                      nalloc_remote_bitmap_layout layout) {
  if (context == NULL || (layout != NALLOC_REMOTE_BITMAP_PACKED &&
                          layout != NALLOC_REMOTE_BITMAP_SPLIT)) {
    return 0;
  }
  uint16_t result = 0;
  for (uint8_t word_index = 0; word_index < NALLOC_BITMAP_MAX_WORDS;
       ++word_index) {
    const uint64_t value = atomic_load_explicit(
        remote_word_const(context, (remote_location){layout, word_index}),
        memory_order_relaxed);
    result = (uint16_t)(result + population_count(value));
  }
  return result;
}

uintptr_t nalloc_bitmap_local_address(const nalloc_bitmap_context *context) {
  return context == NULL ? 0U : (uintptr_t)&context->local;
}

uintptr_t nalloc_bitmap_remote_address(const nalloc_bitmap_context *context,
                                       nalloc_remote_bitmap_layout layout,
                                       uint8_t word_index) {
  if (context == NULL || word_index >= NALLOC_BITMAP_MAX_WORDS ||
      (layout != NALLOC_REMOTE_BITMAP_PACKED &&
       layout != NALLOC_REMOTE_BITMAP_SPLIT)) {
    return 0U;
  }
  return (uintptr_t)remote_word_const(context,
                                      (remote_location){layout, word_index});
}

size_t nalloc_bitmap_local_record_size(void) {
  return sizeof(local_bitmap_record);
}

size_t nalloc_bitmap_packed_remote_record_size(void) {
  return sizeof(packed_remote_bitmap_record);
}

size_t nalloc_bitmap_split_remote_record_size(void) {
  return sizeof(split_remote_bitmap_record);
}

size_t nalloc_bitmap_context_size(void) {
  return sizeof(struct nalloc_bitmap_context);
}

bool nalloc_bitmap_atomics_are_lock_free(void) {
  return atomic_is_lock_free(&contexts[0].packed_remote.words[0]);
}
