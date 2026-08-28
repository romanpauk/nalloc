#ifndef NALLOC_EXPERIMENTS_SIZE_CLASSES_SIZE_CLASS_MODEL_H
#define NALLOC_EXPERIMENTS_SIZE_CLASSES_SIZE_CLASS_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_SIZE_CLASS_QUANTUM UINT32_C(16)
#define NALLOC_SIZE_CLASS_TINY_LIMIT UINT32_C(128)
#define NALLOC_SIZE_CLASS_SMALL_LIMIT UINT32_C(32768)
#define NALLOC_SIZE_CLASS_MAX_COUNT UINT32_C(48)
#define NALLOC_SIZE_CLASS_OCTAVE_COUNT UINT32_C(8)
#define NALLOC_SIZE_CLASS_MAP_ENTRIES                                          \
  (NALLOC_SIZE_CLASS_SMALL_LIMIT / NALLOC_SIZE_CLASS_QUANTUM)
#define NALLOC_SIZE_CLASS_INVALID UINT8_MAX
#define NALLOC_SHAPE_PAGE_BYTES UINT32_C(4096)
#define NALLOC_SHAPE_MAX_PAGES UINT32_C(32)
#define NALLOC_SHAPE_MAX_SLOTS UINT32_C(256)
#define NALLOC_SHAPE_CONTROL_BYTES UINT32_C(128)
#define NALLOC_SHAPE_DESCRIPTOR_BYTES UINT32_C(8)
#define NALLOC_SHAPE_PAGE_PENALTY_PPM UINT32_C(1000)
#define NALLOC_PROJECTED_CLASS_RECORD_BYTES UINT32_C(24)

typedef uint8_t nalloc_size_class_profile;

#define NALLOC_SIZE_CLASS_PROFILE_40 UINT8_C(0)
#define NALLOC_SIZE_CLASS_PROFILE_44 UINT8_C(1)
#define NALLOC_SIZE_CLASS_PROFILE_48 UINT8_C(2)
#define NALLOC_SIZE_CLASS_PROFILE_COUNT UINT8_C(3)

typedef struct {
  uint32_t sizes[NALLOC_SIZE_CLASS_MAX_COUNT];
  uint8_t octave_offsets[NALLOC_SIZE_CLASS_OCTAVE_COUNT + 1U];
  uint8_t octave_divisions[NALLOC_SIZE_CLASS_OCTAVE_COUNT];
  uint8_t count;
} nalloc_size_class_candidate;

typedef uint8_t nalloc_shape_layout;

#define NALLOC_SHAPE_PACKED UINT8_C(0)
#define NALLOC_SHAPE_PAGE_CONTAINED UINT8_C(1)

typedef struct {
  uint64_t final_word_mask;
  uint32_t tail_bytes;
  uint32_t score_ppm;
  uint16_t slot_count;
  uint8_t slab_pages;
  uint8_t bitmap_words;
  bool has_avoidable_page_crossing;
} nalloc_small_slab_shape;

bool nalloc_size_class_generate(nalloc_size_class_profile profile,
                                nalloc_size_class_candidate *candidate);

const char *nalloc_size_class_profile_name(nalloc_size_class_profile profile);

uint8_t
nalloc_size_class_map_reference(const nalloc_size_class_candidate *candidate,
                                size_t size);

uint8_t
nalloc_size_class_map_compact(const nalloc_size_class_candidate *candidate,
                              size_t size);

uint8_t nalloc_size_class_map_40_arithmetic(size_t size);

void nalloc_size_class_build_full_map(
    const nalloc_size_class_candidate *candidate,
    uint8_t full_map[NALLOC_SIZE_CLASS_MAP_ENTRIES]);

uint8_t nalloc_size_class_map_full(
    const uint8_t full_map[NALLOC_SIZE_CLASS_MAP_ENTRIES], size_t size);

bool nalloc_small_slab_shape_search(uint32_t class_size,
                                    nalloc_shape_layout layout,
                                    nalloc_small_slab_shape *shape);

#ifdef __cplusplus
}
#endif

#endif
