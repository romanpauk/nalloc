#include "test-support/node_maintenance_records.h"

#include <stdatomic.h>

#include "test-support/owner_registry_records.h"

static NALLOC_ALIGNAS(64)
    nalloc_node_maintenance records[NALLOC_TEST_NODE_MAINTENANCE_COUNT];

bool nalloc_test_node_maintenance_reset(uint8_t index) {
  return index < NALLOC_TEST_NODE_MAINTENANCE_COUNT &&
         nalloc_node_maintenance_initialize(&records[index]);
}

nalloc_node_maintenance *nalloc_test_node_maintenance(uint8_t index) {
  return index < NALLOC_TEST_NODE_MAINTENANCE_COUNT ? &records[index] : NULL;
}

size_t nalloc_test_node_maintenance_size(void) {
  return sizeof(nalloc_node_maintenance);
}

size_t nalloc_test_node_maintenance_alignment(void) {
  return _Alignof(nalloc_node_maintenance);
}

// Test corruption hooks deliberately take compact array indices before raw
// atomic words.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool nalloc_test_node_maintenance_force_request(uint8_t index, uint64_t raw) {
  nalloc_node_maintenance *const maintenance =
      nalloc_test_node_maintenance(index);
  if (maintenance == NULL) {
    return false;
  }
  atomic_store_explicit(&maintenance->request, raw, memory_order_relaxed);
  return true;
}

bool nalloc_test_node_maintenance_force_owner_page_limit(uint16_t owner_index,
                                                         uint64_t raw) {
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(owner_index);
  if (owner == NULL) {
    return false;
  }
  atomic_store_explicit(&owner->maintenance_page_limit, raw,
                        memory_order_relaxed);
  return true;
}

bool nalloc_test_node_maintenance_force_owner_report(uint16_t owner_index,
                                                     uint64_t raw) {
  nalloc_owner_registry_record *const owner =
      nalloc_test_owner_registry_record(owner_index);
  if (owner == NULL) {
    return false;
  }
  atomic_store_explicit(&owner->maintenance_report, raw, memory_order_relaxed);
  return true;
}
// NOLINTEND(bugprone-easily-swappable-parameters)
