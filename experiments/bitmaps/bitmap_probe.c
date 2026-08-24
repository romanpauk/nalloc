#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

#include "experiments/bitmaps/bitmap_model.h"

int main(void) {
  nalloc_bitmap_context *context = nalloc_bitmap_context_get(0U);
  if (context == NULL || !nalloc_bitmap_reset(context, 256U, true)) {
    fprintf(stderr, "bitmap context initialization failed\n");
    return 1;
  }
  const uintptr_t local = nalloc_bitmap_local_address(context);
  const uintptr_t packed =
      nalloc_bitmap_remote_address(context, NALLOC_REMOTE_BITMAP_PACKED, 0U);
  const uintptr_t split_first =
      nalloc_bitmap_remote_address(context, NALLOC_REMOTE_BITMAP_SPLIT, 0U);
  const uintptr_t split_last =
      nalloc_bitmap_remote_address(context, NALLOC_REMOTE_BITMAP_SPLIT, 3U);

  printf("cache_line_bytes=%" PRIu32 "\n", NALLOC_BITMAP_CACHE_LINE_BYTES);
  printf("local_record_bytes=%zu\n", nalloc_bitmap_local_record_size());
  printf("packed_remote_record_bytes=%zu\n",
         nalloc_bitmap_packed_remote_record_size());
  printf("split_remote_record_bytes=%zu\n",
         nalloc_bitmap_split_remote_record_size());
  printf("experiment_context_bytes=%zu\n", nalloc_bitmap_context_size());
  printf("atomic_u64_lock_free=%u\n",
         nalloc_bitmap_atomics_are_lock_free() ? 1U : 0U);
  printf("local_aligned=%u\n",
         local % NALLOC_BITMAP_CACHE_LINE_BYTES == 0U ? 1U : 0U);
  printf("packed_remote_aligned=%u\n",
         packed % NALLOC_BITMAP_CACHE_LINE_BYTES == 0U ? 1U : 0U);
  printf("split_words_separated=%u\n",
         split_last - split_first ==
                 (uintptr_t)3U * NALLOC_BITMAP_CACHE_LINE_BYTES
             ? 1U
             : 0U);
  printf("local_to_packed_bytes=%" PRIuPTR "\n", packed - local);
  printf("packed_to_split_bytes=%" PRIuPTR "\n", split_first - packed);
  return 0;
}
