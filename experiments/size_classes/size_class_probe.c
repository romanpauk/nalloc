#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "experiments/size_classes/size_class_model.h"

static const uint32_t synthetic_hot_sizes[] = {
    16, 24, 32, 40, 48, 64, 80, 96, 128, 192, 256, 512, 1024, 4096,
};

typedef struct {
  uint32_t uniform_waste_ppm;
  uint32_t log_uniform_waste_ppm;
  uint32_t hot_set_waste_ppm;
  uint32_t maximum_step_ppm;
  uint32_t packed_average_tail_ppm;
  uint32_t packed_average_pages_milli;
  uint32_t contained_average_tail_ppm;
  uint32_t contained_average_pages_milli;
  uint32_t crossing_class_count;
  uint32_t metadata_bytes_per_live_mib_100;
  uint32_t metadata_bytes_per_live_mib_75;
  uint32_t metadata_bytes_per_live_mib_50;
  uint32_t contained_metadata_bytes_per_live_mib_75;
} candidate_metrics;

typedef struct {
  uint32_t occupancy_percent;
  nalloc_shape_layout layout;
} metadata_measurement;

static uint32_t waste_ppm(uint64_t allocated, uint64_t requested) {
  if (allocated < requested || requested == 0U) {
    return 0;
  }
  return (uint32_t)(((allocated - requested) * UINT64_C(1000000)) / requested);
}

static uint32_t log_uniform_weight(uint32_t size) {
  uint32_t upper = NALLOC_SIZE_CLASS_QUANTUM;
  while (size > upper) {
    upper <<= 1U;
  }
  const uint32_t lower = upper == NALLOC_SIZE_CLASS_QUANTUM ? 0U : upper / 2U;
  const uint32_t width = upper - lower;
  return (NALLOC_SIZE_CLASS_SMALL_LIMIT / 2U) / width;
}

static uint32_t
metadata_per_live_mib(const nalloc_size_class_candidate *candidate,
                      metadata_measurement measurement) {
  long double ratio_sum = 0.0L;
  for (uint8_t index = 0; index < candidate->count; ++index) {
    nalloc_small_slab_shape shape;
    (void)nalloc_small_slab_shape_search(candidate->sizes[index],
                                         measurement.layout, &shape);
    const uint32_t metadata =
        NALLOC_SHAPE_CONTROL_BYTES +
        (uint32_t)shape.slab_pages * NALLOC_SHAPE_DESCRIPTOR_BYTES;
    const uint64_t full_useful =
        (uint64_t)shape.slot_count * candidate->sizes[index];
    ratio_sum += ((long double)metadata * 100.0L) /
                 ((long double)full_useful * measurement.occupancy_percent);
  }
  const long double average_ratio = ratio_sum / candidate->count;
  return (uint32_t)(average_ratio * 1048576.0L + 0.5L);
}

static candidate_metrics
measure_candidate(const nalloc_size_class_candidate *candidate) {
  candidate_metrics metrics = {0};
  uint64_t uniform_requested = 0;
  uint64_t uniform_allocated = 0;
  uint64_t log_requested = 0;
  uint64_t log_allocated = 0;
  for (uint32_t size = 1; size <= NALLOC_SIZE_CLASS_SMALL_LIMIT; ++size) {
    const uint8_t class_id = nalloc_size_class_map_compact(candidate, size);
    const uint32_t class_size = candidate->sizes[class_id];
    uniform_requested += size;
    uniform_allocated += class_size;
    const uint32_t weight = log_uniform_weight(size);
    log_requested += (uint64_t)size * weight;
    log_allocated += (uint64_t)class_size * weight;
  }
  metrics.uniform_waste_ppm = waste_ppm(uniform_allocated, uniform_requested);
  metrics.log_uniform_waste_ppm = waste_ppm(log_allocated, log_requested);

  uint64_t hot_requested = 0;
  uint64_t hot_allocated = 0;
  for (size_t index = 0;
       index < sizeof(synthetic_hot_sizes) / sizeof(synthetic_hot_sizes[0]);
       ++index) {
    const uint32_t size = synthetic_hot_sizes[index];
    const uint8_t class_id = nalloc_size_class_map_compact(candidate, size);
    hot_requested += size;
    hot_allocated += candidate->sizes[class_id];
  }
  metrics.hot_set_waste_ppm = waste_ppm(hot_allocated, hot_requested);

  uint64_t packed_tail_ppm_sum = 0;
  uint64_t packed_page_sum = 0;
  uint64_t contained_tail_ppm_sum = 0;
  uint64_t contained_page_sum = 0;
  for (uint8_t index = 0; index < candidate->count; ++index) {
    if (candidate->sizes[index] > NALLOC_SIZE_CLASS_TINY_LIMIT) {
      const uint32_t previous = candidate->sizes[index - 1U];
      const uint32_t step_ppm =
          (uint32_t)(((uint64_t)(candidate->sizes[index] - previous) *
                      UINT64_C(1000000)) /
                     previous);
      if (step_ppm > metrics.maximum_step_ppm) {
        metrics.maximum_step_ppm = step_ppm;
      }
    }
    nalloc_small_slab_shape shape;
    nalloc_small_slab_shape contained;
    (void)nalloc_small_slab_shape_search(candidate->sizes[index],
                                         NALLOC_SHAPE_PACKED, &shape);
    (void)nalloc_small_slab_shape_search(
        candidate->sizes[index], NALLOC_SHAPE_PAGE_CONTAINED, &contained);
    const uint32_t slab_bytes =
        (uint32_t)shape.slab_pages * NALLOC_SHAPE_PAGE_BYTES;
    const uint32_t contained_slab_bytes =
        (uint32_t)contained.slab_pages * NALLOC_SHAPE_PAGE_BYTES;
    packed_tail_ppm_sum +=
        ((uint64_t)shape.tail_bytes * UINT64_C(1000000)) / slab_bytes;
    contained_tail_ppm_sum +=
        ((uint64_t)contained.tail_bytes * UINT64_C(1000000)) /
        contained_slab_bytes;
    packed_page_sum += shape.slab_pages;
    contained_page_sum += contained.slab_pages;
    metrics.crossing_class_count += shape.has_avoidable_page_crossing ? 1U : 0U;
  }
  metrics.packed_average_tail_ppm =
      (uint32_t)(packed_tail_ppm_sum / candidate->count);
  metrics.packed_average_pages_milli =
      (uint32_t)((packed_page_sum * UINT64_C(1000)) / candidate->count);
  metrics.contained_average_tail_ppm =
      (uint32_t)(contained_tail_ppm_sum / candidate->count);
  metrics.contained_average_pages_milli =
      (uint32_t)((contained_page_sum * UINT64_C(1000)) / candidate->count);
  metrics.metadata_bytes_per_live_mib_100 = metadata_per_live_mib(
      candidate, (metadata_measurement){100U, NALLOC_SHAPE_PACKED});
  metrics.metadata_bytes_per_live_mib_75 = metadata_per_live_mib(
      candidate, (metadata_measurement){75U, NALLOC_SHAPE_PACKED});
  metrics.metadata_bytes_per_live_mib_50 = metadata_per_live_mib(
      candidate, (metadata_measurement){50U, NALLOC_SHAPE_PACKED});
  metrics.contained_metadata_bytes_per_live_mib_75 = metadata_per_live_mib(
      candidate, (metadata_measurement){75U, NALLOC_SHAPE_PAGE_CONTAINED});
  return metrics;
}

static void print_summary(nalloc_size_class_profile profile,
                          const nalloc_size_class_candidate *candidate) {
  const candidate_metrics metrics = measure_candidate(candidate);
  printf("profile=%s\n", nalloc_size_class_profile_name(profile));
  printf("class_count=%" PRIu8 "\n", candidate->count);
  printf("class_boundaries_bytes=%" PRIu32 "\n",
         (uint32_t)candidate->count * 2U);
  printf("compact_mapper_bytes=%" PRIu32 "\n",
         (uint32_t)candidate->count * 2U + NALLOC_SIZE_CLASS_OCTAVE_COUNT * 2U +
             1U);
  printf("projected_class_table_bytes=%" PRIu32 "\n",
         (uint32_t)candidate->count * NALLOC_PROJECTED_CLASS_RECORD_BYTES);
  printf("full_mapper_bytes=%" PRIu32 "\n", NALLOC_SIZE_CLASS_MAP_ENTRIES);
  printf("tls_active_page_bytes=%" PRIu32 "\n",
         (uint32_t)candidate->count * 4U);
  printf("uniform_waste_ppm=%" PRIu32 "\n", metrics.uniform_waste_ppm);
  printf("log_uniform_waste_ppm=%" PRIu32 "\n", metrics.log_uniform_waste_ppm);
  printf("synthetic_hot_set_waste_ppm=%" PRIu32 "\n",
         metrics.hot_set_waste_ppm);
  printf("maximum_step_above_128_ppm=%" PRIu32 "\n", metrics.maximum_step_ppm);
  printf("packed_average_tail_ppm=%" PRIu32 "\n",
         metrics.packed_average_tail_ppm);
  printf("packed_average_pages_milli=%" PRIu32 "\n",
         metrics.packed_average_pages_milli);
  printf("contained_average_tail_ppm=%" PRIu32 "\n",
         metrics.contained_average_tail_ppm);
  printf("contained_average_pages_milli=%" PRIu32 "\n",
         metrics.contained_average_pages_milli);
  printf("packed_crossing_class_count=%" PRIu32 "\n",
         metrics.crossing_class_count);
  printf("metadata_bytes_per_live_mib_100=%" PRIu32 "\n",
         metrics.metadata_bytes_per_live_mib_100);
  printf("metadata_bytes_per_live_mib_75=%" PRIu32 "\n",
         metrics.metadata_bytes_per_live_mib_75);
  printf("metadata_bytes_per_live_mib_50=%" PRIu32 "\n",
         metrics.metadata_bytes_per_live_mib_50);
  printf("contained_metadata_bytes_per_live_mib_75=%" PRIu32 "\n",
         metrics.contained_metadata_bytes_per_live_mib_75);
  printf("classes=");
  for (uint8_t index = 0; index < candidate->count; ++index) {
    printf(index == 0U ? "%" PRIu32 : ",%" PRIu32, candidate->sizes[index]);
  }
  printf("\n\n");
}

static void print_csv_rows(nalloc_size_class_profile profile,
                           const nalloc_size_class_candidate *candidate) {
  const char *name = nalloc_size_class_profile_name(profile);
  for (uint8_t index = 0; index < candidate->count; ++index) {
    nalloc_small_slab_shape packed;
    nalloc_small_slab_shape contained;
    const uint32_t class_size = candidate->sizes[index];
    (void)nalloc_small_slab_shape_search(class_size, NALLOC_SHAPE_PACKED,
                                         &packed);
    (void)nalloc_small_slab_shape_search(
        class_size, NALLOC_SHAPE_PAGE_CONTAINED, &contained);
    printf("%s,%" PRIu8 ",%" PRIu32 ",packed,%" PRIu8 ",%" PRIu16 ",%" PRIu8
           ",%" PRIu32 ",%" PRIu32 ",%u\n",
           name, index, class_size, packed.slab_pages, packed.slot_count,
           packed.bitmap_words, packed.tail_bytes, packed.score_ppm,
           packed.has_avoidable_page_crossing ? 1U : 0U);
    printf("%s,%" PRIu8 ",%" PRIu32 ",contained,%" PRIu8 ",%" PRIu16 ",%" PRIu8
           ",%" PRIu32 ",%" PRIu32 ",%u\n",
           name, index, class_size, contained.slab_pages, contained.slot_count,
           contained.bitmap_words, contained.tail_bytes, contained.score_ppm,
           contained.has_avoidable_page_crossing ? 1U : 0U);
  }
}

int main(int argc, char **argv) {
  const bool csv = argc == 2 && strcmp(argv[1], "--csv") == 0;
  if (argc > 2 || (argc == 2 && !csv)) {
    fprintf(stderr, "usage: %s [--csv]\n", argv[0]);
    return 2;
  }
  if (csv) {
    printf("profile,class_id,class_size,layout,slab_pages,slot_count,"
           "bitmap_words,tail_bytes,score_ppm,avoidable_crossing\n");
  }
  for (nalloc_size_class_profile profile = NALLOC_SIZE_CLASS_PROFILE_40;
       profile < NALLOC_SIZE_CLASS_PROFILE_COUNT; ++profile) {
    nalloc_size_class_candidate candidate;
    if (!nalloc_size_class_generate(profile, &candidate)) {
      fprintf(stderr, "candidate generation failed\n");
      return 1;
    }
    if (csv) {
      print_csv_rows(profile, &candidate);
    } else {
      print_summary(profile, &candidate);
    }
  }
  return 0;
}
