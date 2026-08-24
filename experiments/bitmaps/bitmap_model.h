#ifndef NALLOC_EXPERIMENTS_BITMAPS_BITMAP_MODEL_H
#define NALLOC_EXPERIMENTS_BITMAPS_BITMAP_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_BITMAP_WORD_BITS UINT32_C(64)
#define NALLOC_BITMAP_MAX_WORDS UINT32_C(4)
#define NALLOC_BITMAP_MAX_SLOTS UINT32_C(256)
#define NALLOC_BITMAP_CACHE_LINE_BYTES UINT32_C(64)
#define NALLOC_BITMAP_CONTEXT_COUNT UINT32_C(16)

typedef uint8_t nalloc_remote_bitmap_layout;

#define NALLOC_REMOTE_BITMAP_PACKED UINT8_C(0)
#define NALLOC_REMOTE_BITMAP_SPLIT UINT8_C(1)

typedef struct nalloc_bitmap_context nalloc_bitmap_context;

typedef struct {
  uint64_t words[NALLOC_BITMAP_MAX_WORDS];
  uint16_t returned_count;
  bool overlap_with_local;
} nalloc_bitmap_drain_result;

nalloc_bitmap_context *nalloc_bitmap_context_get(uint32_t context_id);

bool nalloc_bitmap_reset(nalloc_bitmap_context *context, uint16_t slot_count,
                         bool locally_available);

bool nalloc_bitmap_local_allocate(nalloc_bitmap_context *context,
                                  uint16_t *slot);

bool nalloc_bitmap_local_free(nalloc_bitmap_context *context, uint16_t slot);

bool nalloc_bitmap_remote_return(nalloc_bitmap_context *context, uint16_t slot,
                                 nalloc_remote_bitmap_layout layout);

/* Fast variants require a valid context and a slot below 256. */
void nalloc_bitmap_remote_return_packed_fast(nalloc_bitmap_context *context,
                                             uint16_t slot);
void nalloc_bitmap_remote_return_split_fast(nalloc_bitmap_context *context,
                                            uint16_t slot);

bool nalloc_bitmap_drain(nalloc_bitmap_context *context,
                         nalloc_remote_bitmap_layout layout,
                         nalloc_bitmap_drain_result *result);

bool nalloc_bitmap_drain_fast(nalloc_bitmap_context *context,
                              nalloc_remote_bitmap_layout layout);

/* The owner calls these with a valid initialized context. */
void nalloc_bitmap_drain_packed_fast(nalloc_bitmap_context *context);
void nalloc_bitmap_drain_split_fast(nalloc_bitmap_context *context);

uint16_t nalloc_bitmap_local_available(const nalloc_bitmap_context *context);

uint16_t nalloc_bitmap_remote_pending(const nalloc_bitmap_context *context,
                                      nalloc_remote_bitmap_layout layout);

uintptr_t nalloc_bitmap_local_address(const nalloc_bitmap_context *context);

uintptr_t nalloc_bitmap_remote_address(const nalloc_bitmap_context *context,
                                       nalloc_remote_bitmap_layout layout,
                                       uint8_t word_index);

size_t nalloc_bitmap_local_record_size(void);
size_t nalloc_bitmap_packed_remote_record_size(void);
size_t nalloc_bitmap_split_remote_record_size(void);
size_t nalloc_bitmap_context_size(void);
bool nalloc_bitmap_atomics_are_lock_free(void);

#ifdef __cplusplus
}
#endif

#endif
