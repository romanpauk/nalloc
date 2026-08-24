#ifndef NALLOC_TEST_SUPPORT_ABANDONED_SETS_H
#define NALLOC_TEST_SUPPORT_ABANDONED_SETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/abandoned_set.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_ABANDONED_SET_COUNT UINT8_C(4)

bool nalloc_test_abandoned_set_reset(uint8_t set_index);
nalloc_abandoned_set *nalloc_test_abandoned_set(uint8_t set_index);
size_t nalloc_test_abandoned_set_size(void);
size_t nalloc_test_abandoned_set_alignment(void);

/* Quiescent stalled-publication and corruption hooks. */
bool nalloc_test_abandoned_set_force_group(uint8_t set_index, uint8_t group,
                                           uint64_t raw);
bool nalloc_test_abandoned_set_load_group(uint8_t set_index, uint8_t group,
                                          uint64_t *raw);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
