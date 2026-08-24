#include "experiments/reciprocals/reciprocal_model.h"

#include <limits.h>
#include <stddef.h>

bool nalloc_reciprocal_generate(uint32_t divisor,
                                nalloc_reciprocal_u32 *reciprocal) {
  if (reciprocal == NULL || divisor < NALLOC_RECIPROCAL_MIN_DIVISOR ||
      divisor > NALLOC_RECIPROCAL_MAX_DIVISOR) {
    return false;
  }

  const uint64_t scale = UINT64_C(1) << NALLOC_RECIPROCAL_FRACTION_BITS;
  reciprocal->divisor = divisor;
  reciprocal->multiplier =
      (uint32_t)((scale + (uint64_t)divisor - UINT64_C(1)) / divisor);
  return true;
}

nalloc_reciprocal_result
nalloc_reciprocal_divide(nalloc_reciprocal_u32 reciprocal, uint32_t numerator) {
  uint32_t quotient =
      (uint32_t)(((uint64_t)numerator * (uint64_t)reciprocal.multiplier) >>
                 NALLOC_RECIPROCAL_FRACTION_BITS);
  const uint64_t product = (uint64_t)quotient * reciprocal.divisor;
  const bool corrected = product > numerator;
  quotient -= corrected ? UINT32_C(1) : UINT32_C(0);

  const nalloc_reciprocal_result result = {
      .quotient = quotient,
      .remainder = numerator - (quotient * reciprocal.divisor),
      .corrected = corrected,
  };
  return result;
}

nalloc_reciprocal_result nalloc_runtime_divide(uint32_t divisor,
                                               uint32_t numerator) {
  const nalloc_reciprocal_result result = {
      .quotient = numerator / divisor,
      .remainder = numerator % divisor,
      .corrected = false,
  };
  return result;
}

uint32_t nalloc_reciprocal_quotient_bounded(nalloc_reciprocal_u32 reciprocal,
                                            uint32_t numerator) {
  return (uint32_t)(((uint64_t)numerator * (uint64_t)reciprocal.multiplier) >>
                    NALLOC_RECIPROCAL_FRACTION_BITS);
}

bool nalloc_slot_from_address_checked(nalloc_reciprocal_u32 reciprocal,
                                      uintptr_t slab_base, uintptr_t address,
                                      uint32_t slab_bytes, uint16_t slot_count,
                                      uint16_t *slot) {
  if (slot == NULL || address < slab_base || slab_bytes == 0U ||
      slab_bytes > NALLOC_RECIPROCAL_MAX_SLAB_BYTES || slot_count == 0U) {
    return false;
  }

  const uintptr_t wide_offset = address - slab_base;
  if (wide_offset >= slab_bytes || wide_offset > UINT32_MAX) {
    return false;
  }

  const uint32_t offset = (uint32_t)wide_offset;
  const uint32_t quotient =
      nalloc_reciprocal_quotient_bounded(reciprocal, offset);
  if (quotient * reciprocal.divisor != offset || quotient >= slot_count) {
    return false;
  }

  *slot = (uint16_t)quotient;
  return true;
}
