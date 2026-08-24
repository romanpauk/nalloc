#ifndef NALLOC_EXPERIMENTS_RECIPROCALS_RECIPROCAL_MODEL_H
#define NALLOC_EXPERIMENTS_RECIPROCALS_RECIPROCAL_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_RECIPROCAL_FRACTION_BITS UINT32_C(32)
#define NALLOC_RECIPROCAL_MIN_DIVISOR UINT32_C(16)
#define NALLOC_RECIPROCAL_MAX_DIVISOR UINT32_C(32768)
#define NALLOC_RECIPROCAL_MAX_SLAB_BYTES UINT32_C(131072)

typedef struct {
  uint32_t divisor;
  uint32_t multiplier;
} nalloc_reciprocal_u32;

typedef struct {
  uint32_t quotient;
  uint32_t remainder;
  bool corrected;
} nalloc_reciprocal_result;

bool nalloc_reciprocal_generate(uint32_t divisor,
                                nalloc_reciprocal_u32 *reciprocal);

/* Requires a reciprocal produced by nalloc_reciprocal_generate(). */
nalloc_reciprocal_result
nalloc_reciprocal_divide(nalloc_reciprocal_u32 reciprocal, uint32_t numerator);

/* Requires numerator < NALLOC_RECIPROCAL_MAX_SLAB_BYTES. */
uint32_t nalloc_reciprocal_quotient_bounded(nalloc_reciprocal_u32 reciprocal,
                                            uint32_t numerator);

/* Runtime-division reference with the same result shape for measurement. */
nalloc_reciprocal_result nalloc_runtime_divide(uint32_t divisor,
                                               uint32_t numerator);

/*
 * Validates an exact object start without subtracting unrelated pointers.
 * The slab must fit the bounded small-slab geometry used by this experiment.
 * Requires a reciprocal produced by nalloc_reciprocal_generate().
 */
bool nalloc_slot_from_address_checked(nalloc_reciprocal_u32 reciprocal,
                                      uintptr_t slab_base, uintptr_t address,
                                      uint32_t slab_bytes, uint16_t slot_count,
                                      uint16_t *slot);

#ifdef __cplusplus
}
#endif

#endif
