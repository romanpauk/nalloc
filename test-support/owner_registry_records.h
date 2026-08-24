#ifndef NALLOC_TEST_SUPPORT_OWNER_REGISTRY_RECORDS_H
#define NALLOC_TEST_SUPPORT_OWNER_REGISTRY_RECORDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/owner_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_OWNER_REGISTRY_RECORD_COUNT                                \
  NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX

bool nalloc_test_owner_registry_record_reset(uint16_t record_index);
bool nalloc_test_owner_registry_record_range_reset(uint16_t first_record,
                                                   uint16_t record_count);
nalloc_owner_registry_record *
nalloc_test_owner_registry_record(uint16_t record_index);
size_t nalloc_test_owner_registry_record_size(void);
size_t nalloc_test_owner_registry_record_alignment(void);

/* Quiescent corruption and exhaustion-boundary hooks. */
bool nalloc_test_owner_registry_force_control(uint16_t record_index,
                                              uint64_t raw);
bool nalloc_test_owner_registry_force_queue(uint16_t record_index,
                                            uint64_t raw);
bool nalloc_test_owner_registry_load_queue(uint16_t record_index,
                                           uint64_t *raw);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
