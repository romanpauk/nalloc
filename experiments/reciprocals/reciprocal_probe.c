#include "experiments/reciprocals/reciprocal_model.h"
#include "experiments/size_classes/size_class_model.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static bool probe_profile(nalloc_size_class_profile profile) {
  nalloc_size_class_candidate candidate;
  if (!nalloc_size_class_generate(profile, &candidate)) {
    return false;
  }

  uint64_t profile_offsets = 0U;
  uint64_t profile_corrections = 0U;
  printf("profile,class,size,slab_bytes,slots,multiplier,corrections,rate\n");
  for (uint8_t class_id = 0U; class_id < candidate.count; ++class_id) {
    const uint32_t class_size = candidate.sizes[class_id];
    nalloc_small_slab_shape shape;
    nalloc_reciprocal_u32 reciprocal;
    if (!nalloc_small_slab_shape_search(class_size, NALLOC_SHAPE_PACKED,
                                        &shape) ||
        !nalloc_reciprocal_generate(class_size, &reciprocal)) {
      return false;
    }

    const uint32_t slab_bytes =
        (uint32_t)shape.slab_pages * NALLOC_SHAPE_PAGE_BYTES;
    uint64_t corrections = 0U;
    for (uint32_t offset = 0U; offset < slab_bytes; ++offset) {
      const nalloc_reciprocal_result result =
          nalloc_reciprocal_divide(reciprocal, offset);
      if (result.quotient != offset / class_size ||
          result.remainder != offset % class_size ||
          nalloc_reciprocal_quotient_bounded(reciprocal, offset) !=
              offset / class_size) {
        fprintf(stderr,
                "reciprocal mismatch: profile=%s class=%" PRIu8
                " offset=%" PRIu32 "\n",
                nalloc_size_class_profile_name(profile), class_id, offset);
        return false;
      }
      corrections += result.corrected ? UINT64_C(1) : UINT64_C(0);
    }

    const double rate = (double)corrections / (double)slab_bytes;
    printf("%s,%" PRIu8 ",%" PRIu32 ",%" PRIu32 ",%" PRIu16 ",%" PRIu32
           ",%" PRIu64 ",%.9f\n",
           nalloc_size_class_profile_name(profile), class_id, class_size,
           slab_bytes, shape.slot_count, reciprocal.multiplier, corrections,
           rate);
    profile_offsets += slab_bytes;
    profile_corrections += corrections;
  }

  printf("summary profile=%s classes=%" PRIu8 " multiplier_bytes=%" PRIu32
         " verified_offsets=%" PRIu64 " corrections=%" PRIu64
         " correction_rate=%.9f\n",
         nalloc_size_class_profile_name(profile), candidate.count,
         (uint32_t)candidate.count * (uint32_t)sizeof(uint32_t),
         profile_offsets, profile_corrections,
         (double)profile_corrections / (double)profile_offsets);
  return true;
}

int main(void) {
  const nalloc_size_class_profile profiles[] = {
      NALLOC_SIZE_CLASS_PROFILE_40,
      NALLOC_SIZE_CLASS_PROFILE_48,
  };
  const size_t profile_count = sizeof(profiles) / sizeof(profiles[0]);
  for (size_t index = 0U; index < profile_count; ++index) {
    if (!probe_profile(profiles[index])) {
      return 1;
    }
  }
  return 0;
}
