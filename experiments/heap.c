#define _GNU_SOURCE
#include "heap.h"
#include "block.h"
#include "report.h"
#include <string.h>

static size_t mapping_bytes(const void *address) {
  FILE *maps = fopen("/proc/self/maps", "r");
  require(maps != NULL);
  char line[512];
  unsigned long begin = 0, end = 0;
  size_t bytes = 0;
  while (fgets(line, sizeof(line), maps) != NULL) {
    if (sscanf(line, "%lx-%lx", &begin, &end) == 2 &&
        begin == (uintptr_t)address) {
      bytes = end - begin;
      break;
    }
  }
  require(fclose(maps) == 0);
  return bytes;
}

static void snapshot(const char *stage, long before, na_heap *heap,
                     na_root *root) {
  // This single-thread probe uses one record group; include its resident pages.
  void *group = atomic_load(&heap->threads);
  unsigned records = resident(group, mapping_bytes(group), heap->pool.page);
  report(stage, before, &heap->pool, root, records);
}

int main(int argc, char **argv) {
  size_t budget = SIZE_MAX;
  bool huge = false;
  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--huge") == 0) {
      huge = true;
    } else {
      require(strcmp(argv[i], "--retain") == 0 && i + 1 < argc);
      char *end = NULL;
      budget = strtoull(argv[++i], &end, 10);
      require(end != argv[i] && *end == '\0');
    }
  }
  na_heap heap;
  void *volatile objects[1024] = {0};
  require(na_heap_init(&heap, huge));
  na_heap_retain(&heap, budget);
  (void)mapping_bytes(&heap); // Warm the reporting path before counting faults.
  printf("page_bytes=%zu heap_bytes=%zu huge_advice=%u "
         "metadata_includes_thread_records=1 retain_bytes=%zu\n",
         heap.pool.page, sizeof(heap), (unsigned)heap.pool.huge, budget);
  puts("stage,minor_faults,payload_resident_pages,metadata_resident_pages,"
       "payload_rss_kib,anon_huge_kib,retained_free_pages");
  long before = faults();
  objects[0] = na_heap_alloc(&heap, 2048);
  require(objects[0] != NULL);
  na_root *root = na_root_find(&heap.pool, objects[0]);
  size_t bytes = (size_t)root->capacity * root->page;
  require(bytes == 2097152U * heap.pool.growth);
  snapshot("first_object_untouched", before, &heap, root);
  before = faults();
  for (unsigned i = 1; i < 1024; ++i) {
    objects[i] = na_heap_alloc(&heap, 2048);
    require(objects[i] != NULL && na_root_find(&heap.pool, objects[i]) == root);
  }
  require(root->next == NULL && resident(root->data, bytes, root->page) == 0);
  snapshot("all_fixed_metadata", before, &heap, root);
  before = faults();
  for (unsigned i = 0; i < 1024; ++i) {
    *(unsigned char *)objects[i] = 73;
  }
  snapshot("fixed_payload_touch", before, &heap, root);
  before = faults();
  for (unsigned i = 1; i < 1024; ++i) {
    na_heap_free(&heap, objects[i]);
  }
  na_heap_collect(&heap);
  snapshot("collect_with_survivor", before, &heap, root);
  require(*(unsigned char *)objects[0] == 73);
  before = faults();
  na_heap_free(&heap, objects[0]);
  na_heap_collect(&heap);
  snapshot("all_returned", before, &heap, root);
  before = faults();
  unsigned char *large = na_heap_alloc(&heap, bytes);
  require(large != NULL && na_root_find(&heap.pool, large) == root);
  for (size_t i = 0; i < bytes; i += root->page) {
    large[i] = 42;
  }
  snapshot("retained_large_retype", before, &heap, root);
  na_heap_free(&heap, large);
  before = faults();
  require(na_heap_detach(&heap));
  snapshot("detach", before, &heap, root);
  before = faults();
  require(na_pages_trim(&heap.pool) == root->capacity);
  snapshot("trim", before, &heap, root);
  before = faults();
  large = na_heap_alloc(&heap, bytes);
  require(large != NULL && na_root_find(&heap.pool, large) == root);
  snapshot("large_metadata_after_trim", before, &heap, root);
  before = faults();
  for (size_t i = 0; i < bytes; i += root->page) {
    large[i] = 42;
  }
  snapshot("large_payload_after_trim", before, &heap, root);
  na_heap_free(&heap, large);
  require(na_heap_detach(&heap));
  require(na_heap_destroy(&heap));
  return 0;
}
