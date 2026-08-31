#ifndef NALLOC_TEST_SUPPORT_NODE_MAINTENANCE_RECORDS_H
#define NALLOC_TEST_SUPPORT_NODE_MAINTENANCE_RECORDS_H

#include "nalloc/internal/node_maintenance.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_NODE_MAINTENANCE_COUNT UINT8_C(2)

bool nalloc_test_node_maintenance_reset(uint8_t index);
nalloc_node_maintenance *nalloc_test_node_maintenance(uint8_t index);
size_t nalloc_test_node_maintenance_size(void);
size_t nalloc_test_node_maintenance_alignment(void);

/* Quiescent corruption and generation-ceiling hooks. */
bool nalloc_test_node_maintenance_force_request(uint8_t index, uint64_t raw);
bool nalloc_test_node_maintenance_force_owner_page_limit(uint16_t owner_index,
                                                         uint64_t raw);
bool nalloc_test_node_maintenance_force_owner_report(uint16_t owner_index,
                                                     uint64_t raw);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
