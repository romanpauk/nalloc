#ifndef NALLOC_EXPERIMENTS_VM_DISCARD_MODEL_H
#define NALLOC_EXPERIMENTS_VM_DISCARD_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_DISCARD_HUGE_ALIGNMENT ((size_t)UINT32_C(2097152))
#define NALLOC_DISCARD_PATTERN UINT8_C(0xa5)
#define NALLOC_DISCARD_RETOUCH_PATTERN UINT8_C(0x5a)

typedef uint8_t nalloc_discard_mode;

#define NALLOC_DISCARD_RETAIN UINT8_C(0)
#define NALLOC_DISCARD_LAZY UINT8_C(1)
#define NALLOC_DISCARD_EAGER UINT8_C(2)

typedef uint8_t nalloc_thp_mode;

#define NALLOC_THP_DEFAULT UINT8_C(0)
#define NALLOC_THP_DISABLE UINT8_C(1)
#define NALLOC_THP_ENABLE UINT8_C(2)

typedef uint8_t nalloc_discard_reclaim_mode;

#define NALLOC_DISCARD_RECLAIM_NONE UINT8_C(0)
#define NALLOC_DISCARD_RECLAIM_PAGEOUT UINT8_C(1)

typedef struct {
  void *base;
  size_t bytes;
  size_t page_size;
  void *mapping_base;
  size_t mapping_bytes;
  bool needs_commit;
} nalloc_discard_region;

typedef struct {
  uint64_t minor;
  uint64_t major;
  bool separate;
} nalloc_fault_count;

typedef struct {
  size_t page_count;
  size_t resident_pages;
  uint64_t rss_bytes;
  uint64_t anonymous_huge_bytes;
  bool rss_available;
} nalloc_mapping_observation;

typedef struct {
  size_t page_count;
  size_t preserved_pages;
  size_t zero_pages;
  size_t other_pages;
} nalloc_content_observation;

typedef struct {
  uint8_t expected;
  uint8_t replacement;
} nalloc_retouch_pattern;

const char *nalloc_discard_mode_name(nalloc_discard_mode mode);
const char *nalloc_thp_mode_name(nalloc_thp_mode mode);
const char *nalloc_discard_reclaim_mode_name(nalloc_discard_reclaim_mode mode);

size_t nalloc_system_page_size(void);

bool nalloc_discard_region_create(size_t bytes, nalloc_discard_region *region);
void nalloc_discard_region_destroy(nalloc_discard_region *region);

bool nalloc_discard_region_fill(nalloc_discard_region *region, uint8_t value);
bool nalloc_discard_region_apply(nalloc_discard_region *region,
                                 nalloc_discard_mode mode, int *error_code);
/* Experiment-only targeted reclamation. PAGEOUT asks a supported kernel to
 * reclaim this guarded payload mapping; it does not represent a process-wide
 * or node-wide memory-pressure signal. */
bool nalloc_discard_region_reclaim(nalloc_discard_region *region,
                                   nalloc_discard_reclaim_mode mode,
                                   int *error_code);
bool nalloc_discard_region_retouch(nalloc_discard_region *region,
                                   nalloc_retouch_pattern pattern,
                                   nalloc_content_observation *observation);
bool nalloc_discard_region_write_pages(nalloc_discard_region *region,
                                       uint8_t value, size_t *page_count);

bool nalloc_discard_region_advise_thp(nalloc_discard_region *region,
                                      nalloc_thp_mode mode, int *error_code);
bool nalloc_discard_region_observe(const nalloc_discard_region *region,
                                   nalloc_mapping_observation *observation);

bool nalloc_fault_count_read(nalloc_fault_count *count);
bool nalloc_fault_count_delta(nalloc_fault_count after,
                              nalloc_fault_count before,
                              nalloc_fault_count *delta);

#ifdef __cplusplus
}
#endif

#endif
