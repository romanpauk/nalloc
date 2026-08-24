#ifndef NALLOC_TEST_SUPPORT_REGISTRY_SLOT_POOLS_H
#define NALLOC_TEST_SUPPORT_REGISTRY_SLOT_POOLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/registry_slot_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_REGISTRY_SLOT_POOL_COUNT UINT8_C(4)

bool nalloc_test_registry_slot_pool_reset(uint8_t pool_index,
                                          uint16_t first_slot,
                                          uint16_t slot_count);
nalloc_registry_slot_pool *nalloc_test_registry_slot_pool(uint8_t pool_index);
size_t nalloc_test_registry_slot_pool_size(void);
size_t nalloc_test_registry_slot_pool_alignment(void);

/* Quiescent corruption hook. */
bool nalloc_test_registry_slot_pool_force_word(uint8_t pool_index,
                                               uint8_t word_index,
                                               uint64_t value);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
