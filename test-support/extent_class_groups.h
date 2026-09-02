#ifndef NALLOC_TEST_SUPPORT_EXTENT_CLASS_GROUPS_H
#define NALLOC_TEST_SUPPORT_EXTENT_CLASS_GROUPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nalloc/internal/extent_class.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_TEST_EXTENT_CLASS_GROUP_COUNT UINT32_C(32)

bool nalloc_test_extent_class_group_reset(uint32_t group_index,
                                        nalloc_extent_class_id extent_class,
                                        nalloc_chunk_id first_chunk,
                                        uint16_t extent_count);
nalloc_extent_class_group *nalloc_test_extent_class_group(uint32_t group_index);
size_t nalloc_test_extent_class_group_size(void);
size_t nalloc_test_extent_class_group_alignment(void);

/* Quiescent hooks model a releaser paused between the authoritative leaf and
 * advisory summary publications. */
bool nalloc_test_extent_class_leaf_only_release(uint32_t group_index,
                                              nalloc_extent_id extent);
bool nalloc_test_extent_class_summary_only_publish(uint32_t group_index,
                                                 uint8_t word);
bool nalloc_test_extent_class_set_searched(uint32_t group_index,
                                         uint32_t searched);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
