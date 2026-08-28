#include "experiments/size_classes/size_class_model.h"

#include <limits.h>

static const uint32_t baseline_40[] = {
    16,   32,   48,    64,    80,    96,    112,   128,   160,   192,
    224,  256,  320,   384,   448,   512,   640,   768,   896,   1024,
    1280, 1536, 1792,  2048,  2560,  3072,  3584,  4096,  5120,  6144,
    7168, 8192, 10240, 12288, 14336, 16384, 20480, 24576, 28672, 32768,
};

static const uint32_t geometric_fifths_q16[] = {
    75281, 86475, 99334, 114105, 131072,
};

static uint32_t round_scaled_to_quantum(uint64_t scaled_q16) {
  const uint64_t scaled_quantum = (uint64_t)NALLOC_SIZE_CLASS_QUANTUM << 16U;
  const uint64_t units = (scaled_q16 + scaled_quantum / 2U) / scaled_quantum;
  return (uint32_t)(units * NALLOC_SIZE_CLASS_QUANTUM);
}

static unsigned int floor_log2_size(size_t value) {
#if defined(__GNUC__) || defined(__clang__)
  if (sizeof(size_t) == sizeof(unsigned long long)) {
    return (unsigned int)(sizeof(unsigned long long) * CHAR_BIT - 1U) -
           (unsigned int)__builtin_clzll((unsigned long long)value);
  }
  return (unsigned int)(sizeof(unsigned int) * CHAR_BIT - 1U) -
         (unsigned int)__builtin_clz((unsigned int)value);
#else
  unsigned int result = 0;
  while (value > 1U) {
    value >>= 1U;
    ++result;
  }
  return result;
#endif
}

static bool fill_profile_40(nalloc_size_class_candidate *candidate) {
  for (size_t index = 0; index < sizeof(baseline_40) / sizeof(baseline_40[0]);
       ++index) {
    candidate->sizes[index] = baseline_40[index];
  }
  candidate->count = (uint8_t)(sizeof(baseline_40) / sizeof(baseline_40[0]));
  for (uint32_t octave = 0; octave < NALLOC_SIZE_CLASS_OCTAVE_COUNT; ++octave) {
    candidate->octave_offsets[octave] = (uint8_t)(8U + octave * 4U);
    candidate->octave_divisions[octave] = 4U;
  }
  candidate->octave_offsets[NALLOC_SIZE_CLASS_OCTAVE_COUNT] = candidate->count;
  return true;
}

static bool fill_mixed_profile(nalloc_size_class_profile profile,
                               nalloc_size_class_candidate *candidate) {
  for (uint32_t index = 0; index < 8U; ++index) {
    candidate->sizes[index] = (index + 1U) * NALLOC_SIZE_CLASS_QUANTUM;
  }
  uint32_t output = 8U;
  for (uint32_t octave = 0; octave < NALLOC_SIZE_CLASS_OCTAVE_COUNT; ++octave) {
    const bool use_fifths =
        profile == NALLOC_SIZE_CLASS_PROFILE_48 || octave < 4U;
    const uint32_t divisions = use_fifths ? 5U : 4U;
    const uint32_t base = NALLOC_SIZE_CLASS_TINY_LIMIT << octave;
    candidate->octave_offsets[octave] = (uint8_t)output;
    candidate->octave_divisions[octave] = (uint8_t)divisions;
    for (uint32_t step = 1; step <= divisions; ++step) {
      uint32_t size = 0;
      if (use_fifths) {
        const uint64_t scaled =
            (uint64_t)base * geometric_fifths_q16[step - 1U];
        size = round_scaled_to_quantum(scaled);
      } else {
        size = base + (base / 4U) * step;
      }
      if (output >= NALLOC_SIZE_CLASS_MAX_COUNT ||
          size <= candidate->sizes[output - 1U]) {
        return false;
      }
      candidate->sizes[output] = size;
      ++output;
    }
  }
  candidate->count = (uint8_t)output;
  candidate->octave_offsets[NALLOC_SIZE_CLASS_OCTAVE_COUNT] = candidate->count;
  return (profile == NALLOC_SIZE_CLASS_PROFILE_44 && output == 44U) ||
         (profile == NALLOC_SIZE_CLASS_PROFILE_48 && output == 48U);
}

bool nalloc_size_class_generate(nalloc_size_class_profile profile,
                                nalloc_size_class_candidate *candidate) {
  if (candidate == NULL) {
    return false;
  }
  *candidate = (nalloc_size_class_candidate){0};
  if (profile == NALLOC_SIZE_CLASS_PROFILE_40) {
    return fill_profile_40(candidate);
  }
  if (profile == NALLOC_SIZE_CLASS_PROFILE_44 ||
      profile == NALLOC_SIZE_CLASS_PROFILE_48) {
    return fill_mixed_profile(profile, candidate);
  }
  return false;
}

const char *nalloc_size_class_profile_name(nalloc_size_class_profile profile) {
  switch (profile) {
  case NALLOC_SIZE_CLASS_PROFILE_40:
    return "c40";
  case NALLOC_SIZE_CLASS_PROFILE_44:
    return "c44";
  case NALLOC_SIZE_CLASS_PROFILE_48:
    return "c48";
  default:
    return "invalid";
  }
}

uint8_t
nalloc_size_class_map_reference(const nalloc_size_class_candidate *candidate,
                                size_t size) {
  if (candidate == NULL || size == 0U || size > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    return NALLOC_SIZE_CLASS_INVALID;
  }
  for (uint8_t index = 0; index < candidate->count; ++index) {
    if (size <= candidate->sizes[index]) {
      return index;
    }
  }
  return NALLOC_SIZE_CLASS_INVALID;
}

uint8_t
nalloc_size_class_map_compact(const nalloc_size_class_candidate *candidate,
                              size_t size) {
  if (candidate == NULL || size == 0U || size > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    return NALLOC_SIZE_CLASS_INVALID;
  }
  if (size <= NALLOC_SIZE_CLASS_TINY_LIMIT) {
    return (uint8_t)((size - 1U) / NALLOC_SIZE_CLASS_QUANTUM);
  }
  const unsigned int logarithm = floor_log2_size(size - 1U);
  const unsigned int octave = logarithm - 7U;
  const uint8_t first = candidate->octave_offsets[octave];
  const uint8_t divisions = candidate->octave_divisions[octave];
  if (divisions < 4U || divisions > 5U) {
    return NALLOC_SIZE_CLASS_INVALID;
  }
  uint8_t index = (uint8_t)(first + (uint8_t)(size > candidate->sizes[first]) +
                            (uint8_t)(size > candidate->sizes[first + 1U]) +
                            (uint8_t)(size > candidate->sizes[first + 2U]));
  if (divisions == 5U) {
    index = (uint8_t)(index + (uint8_t)(size > candidate->sizes[first + 3U]));
  }
  return index;
}

uint8_t nalloc_size_class_map_40_arithmetic(size_t size) {
  if (size == 0U || size > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    return NALLOC_SIZE_CLASS_INVALID;
  }
  if (size <= NALLOC_SIZE_CLASS_TINY_LIMIT) {
    return (uint8_t)((size - 1U) >> 4U);
  }
  const unsigned int octave = floor_log2_size(size - 1U) - 7U;
  const size_t base = (size_t)NALLOC_SIZE_CLASS_TINY_LIMIT << octave;
  const unsigned int step_shift = octave + 5U;
  const size_t subgroup = (size - base - 1U) >> step_shift;
  return (uint8_t)(8U + octave * 4U + subgroup);
}

void nalloc_size_class_build_full_map(
    const nalloc_size_class_candidate *candidate,
    uint8_t full_map[NALLOC_SIZE_CLASS_MAP_ENTRIES]) {
  for (size_t index = 0; index < NALLOC_SIZE_CLASS_MAP_ENTRIES; ++index) {
    const size_t size = (index + 1U) * NALLOC_SIZE_CLASS_QUANTUM;
    full_map[index] = nalloc_size_class_map_reference(candidate, size);
  }
}

uint8_t nalloc_size_class_map_full(
    const uint8_t full_map[NALLOC_SIZE_CLASS_MAP_ENTRIES], size_t size) {
  if (full_map == NULL || size == 0U || size > NALLOC_SIZE_CLASS_SMALL_LIMIT) {
    return NALLOC_SIZE_CLASS_INVALID;
  }
  return full_map[(size - 1U) / NALLOC_SIZE_CLASS_QUANTUM];
}

typedef struct {
  uint32_t class_size;
  uint16_t slots;
} packed_layout;

static bool packed_slots_cross_pages(packed_layout layout) {
  if (layout.class_size >= NALLOC_SHAPE_PAGE_BYTES) {
    return false;
  }
  for (uint16_t slot = 0; slot < layout.slots; ++slot) {
    const uint32_t offset = (uint32_t)slot * layout.class_size;
    if (offset % NALLOC_SHAPE_PAGE_BYTES + layout.class_size >
        NALLOC_SHAPE_PAGE_BYTES) {
      return true;
    }
  }
  return false;
}

static uint64_t final_word_mask(uint16_t slots) {
  const unsigned int valid_bits = slots % 64U;
  return valid_bits == 0U ? UINT64_MAX : (UINT64_C(1) << valid_bits) - 1U;
}

bool nalloc_small_slab_shape_search(uint32_t class_size,
                                    nalloc_shape_layout layout,
                                    nalloc_small_slab_shape *shape) {
  if (shape == NULL || class_size == 0U ||
      class_size > NALLOC_SIZE_CLASS_SMALL_LIMIT ||
      (layout != NALLOC_SHAPE_PACKED &&
       layout != NALLOC_SHAPE_PAGE_CONTAINED)) {
    return false;
  }
  bool found = false;
  nalloc_small_slab_shape best = {0};
  for (uint32_t pages = 1; pages <= NALLOC_SHAPE_MAX_PAGES; ++pages) {
    const uint32_t slab_bytes = pages * NALLOC_SHAPE_PAGE_BYTES;
    uint32_t slots = slab_bytes / class_size;
    if (layout == NALLOC_SHAPE_PAGE_CONTAINED &&
        class_size < NALLOC_SHAPE_PAGE_BYTES) {
      slots = pages * (NALLOC_SHAPE_PAGE_BYTES / class_size);
    }
    if (slots == 0U) {
      continue;
    }
    if (slots > NALLOC_SHAPE_MAX_SLOTS) {
      slots = NALLOC_SHAPE_MAX_SLOTS;
    }
    const uint32_t useful_bytes = slots * class_size;
    const uint32_t tail_bytes = slab_bytes - useful_bytes;
    const uint32_t metadata_bytes =
        NALLOC_SHAPE_CONTROL_BYTES + pages * NALLOC_SHAPE_DESCRIPTOR_BYTES;
    const uint64_t overhead_ppm =
        ((uint64_t)(tail_bytes + metadata_bytes) * UINT64_C(1000000)) /
        useful_bytes;
    const uint64_t score =
        overhead_ppm + (uint64_t)pages * NALLOC_SHAPE_PAGE_PENALTY_PPM;
    if (score > UINT32_MAX) {
      continue;
    }
    if (!found || score < best.score_ppm ||
        (score == best.score_ppm && pages < best.slab_pages)) {
      best.final_word_mask = final_word_mask((uint16_t)slots);
      best.tail_bytes = tail_bytes;
      best.score_ppm = (uint32_t)score;
      best.slot_count = (uint16_t)slots;
      best.slab_pages = (uint8_t)pages;
      best.bitmap_words = (uint8_t)((slots + 63U) / 64U);
      best.has_avoidable_page_crossing =
          layout == NALLOC_SHAPE_PACKED &&
          packed_slots_cross_pages(
              (packed_layout){class_size, (uint16_t)slots});
      found = true;
    }
  }
  if (found) {
    *shape = best;
  }
  return found;
}
