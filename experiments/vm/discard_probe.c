#include "experiments/vm/discard_model.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

typedef struct {
  uint64_t advise_ns;
  uint64_t reclaim_ns;
  uint64_t reclaim_minor_faults;
  uint64_t reclaim_major_faults;
  uint64_t refault_ns;
  uint64_t minor_faults;
  uint64_t major_faults;
  uint64_t write_refault_ns;
  uint64_t write_minor_faults;
  uint64_t write_major_faults;
  uint64_t resident_after_pages;
  uint64_t rss_after_bytes;
  uint64_t huge_after_bytes;
  uint64_t reclaimed_resident_pages;
  uint64_t reclaimed_rss_bytes;
  uint64_t reclaimed_huge_bytes;
  uint64_t preserved_pages;
  uint64_t zero_pages;
  uint64_t other_pages;
  uint32_t samples;
} discard_summary;

typedef struct {
  size_t bytes;
  nalloc_thp_mode thp;
  nalloc_discard_mode mode;
  nalloc_discard_reclaim_mode reclaim;
} discard_sample_config;

static uint64_t monotonic_nanoseconds(void) {
#if defined(_WIN32)
  LARGE_INTEGER counter;
  LARGE_INTEGER frequency;
  if (QueryPerformanceCounter(&counter) == 0 ||
      QueryPerformanceFrequency(&frequency) == 0 || frequency.QuadPart == 0) {
    return 0U;
  }
  return (uint64_t)((long double)counter.QuadPart * 1000000000.0L /
                    (long double)frequency.QuadPart);
#else
  struct timespec value;
  if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) {
    return 0U;
  }
  return (uint64_t)value.tv_sec * UINT64_C(1000000000) +
         (uint64_t)value.tv_nsec;
#endif
}

static bool parse_positive(const char *text, uint64_t *value) {
  errno = 0;
  char *end = NULL;
  const uintmax_t parsed = strtoumax(text, &end, 10);
  if (errno != 0 || end == text || *end != '\0' || parsed == 0U ||
      parsed > UINT64_MAX) {
    return false;
  }
  *value = (uint64_t)parsed;
  return true;
}

static bool select_thp(const char *name, nalloc_thp_mode modes[3],
                       size_t *count) {
  if (strcmp(name, "all") == 0) {
    modes[0] = NALLOC_THP_DEFAULT;
    modes[1] = NALLOC_THP_DISABLE;
    modes[2] = NALLOC_THP_ENABLE;
    *count = 3U;
    return true;
  }
  for (nalloc_thp_mode mode = NALLOC_THP_DEFAULT; mode <= NALLOC_THP_ENABLE;
       ++mode) {
    if (strcmp(name, nalloc_thp_mode_name(mode)) == 0) {
      modes[0] = mode;
      *count = 1U;
      return true;
    }
  }
  return false;
}

static bool select_reclaim(const char *name,
                           nalloc_discard_reclaim_mode *mode) {
  if (mode == NULL) {
    return false;
  }
  for (nalloc_discard_reclaim_mode candidate = NALLOC_DISCARD_RECLAIM_NONE;
       candidate <= NALLOC_DISCARD_RECLAIM_PAGEOUT; ++candidate) {
    if (strcmp(name, nalloc_discard_reclaim_mode_name(candidate)) == 0) {
      *mode = candidate;
      return true;
    }
  }
  return false;
}

static bool measure_sample(discard_sample_config config, uint32_t sample,
                           discard_summary *summary) {
  nalloc_discard_region region;
  if (!nalloc_discard_region_create(config.bytes, &region)) {
    fprintf(stderr, "region creation failed for %zu bytes\n", config.bytes);
    return false;
  }

  int error_code = 0;
  if (!nalloc_discard_region_advise_thp(&region, config.thp, &error_code)) {
    printf("unsupported,thp=%s,mode=%s,error=%d\n",
           nalloc_thp_mode_name(config.thp),
           nalloc_discard_mode_name(config.mode), error_code);
    nalloc_discard_region_destroy(&region);
    return true;
  }

  nalloc_fault_count before_fill;
  nalloc_fault_count after_fill;
  nalloc_fault_count before_advice;
  nalloc_fault_count after_advice;
  nalloc_fault_count before_reclaim;
  nalloc_fault_count after_reclaim;
  nalloc_fault_count after_refault;
  nalloc_fault_count before_write_refault;
  nalloc_fault_count after_write_refault;
  nalloc_fault_count fill_faults;
  nalloc_fault_count advice_faults;
  nalloc_fault_count reclaim_faults;
  nalloc_fault_count refault_faults;
  nalloc_fault_count write_refault_faults;
  nalloc_mapping_observation filled;
  nalloc_mapping_observation discarded;
  nalloc_mapping_observation reclaimed;
  nalloc_mapping_observation refaulted;
  nalloc_mapping_observation write_refaulted;
  nalloc_content_observation content;

  const uint64_t fill_begin = monotonic_nanoseconds();
  const bool fill_ok =
      nalloc_fault_count_read(&before_fill) &&
      nalloc_discard_region_fill(&region, NALLOC_DISCARD_PATTERN);
  const uint64_t fill_end = monotonic_nanoseconds();
  if (!fill_ok || !nalloc_fault_count_read(&after_fill) ||
      !nalloc_fault_count_delta(after_fill, before_fill, &fill_faults) ||
      !nalloc_discard_region_observe(&region, &filled) ||
      !nalloc_fault_count_read(&before_advice)) {
    nalloc_discard_region_destroy(&region);
    return false;
  }

  const uint64_t advice_begin = monotonic_nanoseconds();
  const bool advice_ok =
      nalloc_discard_region_apply(&region, config.mode, &error_code);
  const uint64_t advice_end = monotonic_nanoseconds();
  if (!advice_ok) {
    printf("unsupported,thp=%s,mode=%s,error=%d\n",
           nalloc_thp_mode_name(config.thp),
           nalloc_discard_mode_name(config.mode), error_code);
    nalloc_discard_region_destroy(&region);
    return true;
  }
  if (!nalloc_fault_count_read(&after_advice) ||
      !nalloc_fault_count_delta(after_advice, before_advice, &advice_faults) ||
      !nalloc_discard_region_observe(&region, &discarded) ||
      !nalloc_fault_count_read(&before_reclaim)) {
    nalloc_discard_region_destroy(&region);
    return false;
  }

  const uint64_t reclaim_begin = monotonic_nanoseconds();
  const bool reclaim_ok =
      nalloc_discard_region_reclaim(&region, config.reclaim, &error_code);
  const uint64_t reclaim_end = monotonic_nanoseconds();
  if (!reclaim_ok) {
    printf("unsupported,thp=%s,mode=%s,reclaim=%s,error=%d\n",
           nalloc_thp_mode_name(config.thp),
           nalloc_discard_mode_name(config.mode),
           nalloc_discard_reclaim_mode_name(config.reclaim), error_code);
    nalloc_discard_region_destroy(&region);
    return true;
  }
  if (!nalloc_fault_count_read(&after_reclaim) ||
      !nalloc_fault_count_delta(after_reclaim, before_reclaim,
                                &reclaim_faults) ||
      !nalloc_discard_region_observe(&region, &reclaimed)) {
    nalloc_discard_region_destroy(&region);
    return false;
  }

  const uint64_t refault_begin = monotonic_nanoseconds();
  const bool refault_ok = nalloc_discard_region_retouch(
      &region,
      (nalloc_retouch_pattern){NALLOC_DISCARD_PATTERN,
                               NALLOC_DISCARD_RETOUCH_PATTERN},
      &content);
  const uint64_t refault_end = monotonic_nanoseconds();
  if (!refault_ok || !nalloc_fault_count_read(&after_refault) ||
      !nalloc_fault_count_delta(after_refault, after_reclaim,
                                &refault_faults) ||
      !nalloc_discard_region_observe(&region, &refaulted)) {
    nalloc_discard_region_destroy(&region);
    return false;
  }

  nalloc_discard_region write_region = {0};
  if (!nalloc_discard_region_create(config.bytes, &write_region) ||
      !nalloc_discard_region_advise_thp(&write_region, config.thp,
                                        &error_code) ||
      !nalloc_discard_region_fill(&write_region, NALLOC_DISCARD_PATTERN) ||
      !nalloc_discard_region_apply(&write_region, config.mode, &error_code) ||
      !nalloc_discard_region_reclaim(&write_region, config.reclaim,
                                     &error_code) ||
      !nalloc_fault_count_read(&before_write_refault)) {
    nalloc_discard_region_destroy(&write_region);
    nalloc_discard_region_destroy(&region);
    return false;
  }
  size_t written_pages = 0U;
  const uint64_t write_refault_begin = monotonic_nanoseconds();
  const bool write_refault_ok = nalloc_discard_region_write_pages(
      &write_region, NALLOC_DISCARD_RETOUCH_PATTERN, &written_pages);
  const uint64_t write_refault_end = monotonic_nanoseconds();
  if (!write_refault_ok || written_pages != content.page_count ||
      !nalloc_fault_count_read(&after_write_refault) ||
      !nalloc_fault_count_delta(after_write_refault, before_write_refault,
                                &write_refault_faults) ||
      !nalloc_discard_region_observe(&write_region, &write_refaulted)) {
    nalloc_discard_region_destroy(&write_region);
    nalloc_discard_region_destroy(&region);
    return false;
  }

  printf(
      "sample,thp=%s,mode=%s,reclaim=%s,index=%" PRIu32
      ",pages=%zu,fill_ns=%" PRIu64 ",fill_minor=%" PRIu64
      ",fill_major=%" PRIu64 ",filled_resident=%zu,filled_rss=%" PRIu64
      ",filled_huge=%" PRIu64 ",advise_ns=%" PRIu64 ",advise_minor=%" PRIu64
      ",advise_major=%" PRIu64 ",discarded_resident=%zu,discarded_rss=%" PRIu64
      ",discarded_huge=%" PRIu64 ",reclaim_ns=%" PRIu64
      ",reclaim_minor=%" PRIu64 ",reclaim_major=%" PRIu64
      ",reclaimed_resident=%zu,reclaimed_rss=%" PRIu64
      ",reclaimed_huge=%" PRIu64 ",refault_ns=%" PRIu64
      ",refault_minor=%" PRIu64 ",refault_major=%" PRIu64
      ",refaulted_resident=%zu,refaulted_rss=%" PRIu64
      ",refaulted_huge=%" PRIu64 ",preserved=%zu,zero=%zu,other=%zu\n",
      nalloc_thp_mode_name(config.thp), nalloc_discard_mode_name(config.mode),
      nalloc_discard_reclaim_mode_name(config.reclaim), sample,
      filled.page_count, fill_end - fill_begin, fill_faults.minor,
      fill_faults.major, filled.resident_pages, filled.rss_bytes,
      filled.anonymous_huge_bytes, advice_end - advice_begin,
      advice_faults.minor, advice_faults.major, discarded.resident_pages,
      discarded.rss_bytes, discarded.anonymous_huge_bytes,
      reclaim_end - reclaim_begin, reclaim_faults.minor, reclaim_faults.major,
      reclaimed.resident_pages, reclaimed.rss_bytes,
      reclaimed.anonymous_huge_bytes, refault_end - refault_begin,
      refault_faults.minor, refault_faults.major, refaulted.resident_pages,
      refaulted.rss_bytes, refaulted.anonymous_huge_bytes,
      content.preserved_pages, content.zero_pages, content.other_pages);
  printf(
      "write_refault,thp=%s,mode=%s,reclaim=%s,index=%" PRIu32
      ",pages=%zu,write_ns=%" PRIu64 ",minor=%" PRIu64 ",major=%" PRIu64
      ",resident=%zu,rss=%" PRIu64 ",huge=%" PRIu64 "\n",
      nalloc_thp_mode_name(config.thp), nalloc_discard_mode_name(config.mode),
      nalloc_discard_reclaim_mode_name(config.reclaim), sample, written_pages,
      write_refault_end - write_refault_begin, write_refault_faults.minor,
      write_refault_faults.major, write_refaulted.resident_pages,
      write_refaulted.rss_bytes, write_refaulted.anonymous_huge_bytes);

  summary->advise_ns += advice_end - advice_begin;
  summary->reclaim_ns += reclaim_end - reclaim_begin;
  summary->reclaim_minor_faults += reclaim_faults.minor;
  summary->reclaim_major_faults += reclaim_faults.major;
  summary->refault_ns += refault_end - refault_begin;
  summary->minor_faults += refault_faults.minor;
  summary->major_faults += refault_faults.major;
  summary->write_refault_ns += write_refault_end - write_refault_begin;
  summary->write_minor_faults += write_refault_faults.minor;
  summary->write_major_faults += write_refault_faults.major;
  summary->resident_after_pages += discarded.resident_pages;
  summary->rss_after_bytes += discarded.rss_bytes;
  summary->huge_after_bytes += discarded.anonymous_huge_bytes;
  summary->reclaimed_resident_pages += reclaimed.resident_pages;
  summary->reclaimed_rss_bytes += reclaimed.rss_bytes;
  summary->reclaimed_huge_bytes += reclaimed.anonymous_huge_bytes;
  summary->preserved_pages += content.preserved_pages;
  summary->zero_pages += content.zero_pages;
  summary->other_pages += content.other_pages;
  ++summary->samples;
  nalloc_discard_region_destroy(&write_region);
  nalloc_discard_region_destroy(&region);
  return true;
}

static void print_summary(nalloc_thp_mode thp, nalloc_discard_mode mode,
                          nalloc_discard_reclaim_mode reclaim,
                          const discard_summary *summary) {
  if (summary->samples == 0U) {
    return;
  }
  const uint64_t divisor = summary->samples;
  printf(
      "summary,thp=%s,mode=%s,reclaim=%s,samples=%" PRIu32 ",advise_ns=%" PRIu64
      ",reclaim_ns=%" PRIu64 ",reclaim_minor=%" PRIu64 ",reclaim_major=%" PRIu64
      ",refault_ns=%" PRIu64 ",refault_minor=%" PRIu64 ",refault_major=%" PRIu64
      ",write_refault_ns=%" PRIu64 ",write_minor=%" PRIu64
      ",write_major=%" PRIu64 ",discarded_resident_pages=%" PRIu64
      ",discarded_rss_bytes=%" PRIu64 ",discarded_huge_bytes=%" PRIu64
      ",reclaimed_resident_pages=%" PRIu64 ",reclaimed_rss_bytes=%" PRIu64
      ",reclaimed_huge_bytes=%" PRIu64 ",preserved_pages=%" PRIu64
      ",zero_pages=%" PRIu64 ",other_pages=%" PRIu64 "\n",
      nalloc_thp_mode_name(thp), nalloc_discard_mode_name(mode),
      nalloc_discard_reclaim_mode_name(reclaim), summary->samples,
      summary->advise_ns / divisor, summary->reclaim_ns / divisor,
      summary->reclaim_minor_faults / divisor,
      summary->reclaim_major_faults / divisor, summary->refault_ns / divisor,
      summary->minor_faults / divisor, summary->major_faults / divisor,
      summary->write_refault_ns / divisor,
      summary->write_minor_faults / divisor,
      summary->write_major_faults / divisor,
      summary->resident_after_pages / divisor,
      summary->rss_after_bytes / divisor, summary->huge_after_bytes / divisor,
      summary->reclaimed_resident_pages / divisor,
      summary->reclaimed_rss_bytes / divisor,
      summary->reclaimed_huge_bytes / divisor,
      summary->preserved_pages / divisor, summary->zero_pages / divisor,
      summary->other_pages / divisor);
}

int main(int argument_count, char **arguments) {
  uint64_t bytes_mib = 32U;
  uint64_t iterations = 3U;
  nalloc_discard_reclaim_mode reclaim = NALLOC_DISCARD_RECLAIM_NONE;
  nalloc_thp_mode thp_modes[3] = {0};
  size_t thp_count = 0U;
  if (!select_thp("all", thp_modes, &thp_count)) {
    return 1;
  }

  for (int index = 1; index < argument_count; ++index) {
    if (strncmp(arguments[index], "--bytes-mib=", 12U) == 0) {
      if (!parse_positive(arguments[index] + 12U, &bytes_mib)) {
        return 2;
      }
    } else if (strncmp(arguments[index], "--iterations=", 13U) == 0) {
      if (!parse_positive(arguments[index] + 13U, &iterations) ||
          iterations > UINT32_MAX) {
        return 2;
      }
    } else if (strncmp(arguments[index], "--thp=", 6U) == 0) {
      if (!select_thp(arguments[index] + 6U, thp_modes, &thp_count)) {
        return 2;
      }
    } else if (strncmp(arguments[index], "--reclaim=", 10U) == 0) {
      if (!select_reclaim(arguments[index] + 10U, &reclaim)) {
        return 2;
      }
    } else {
      fprintf(stderr,
              "usage: %s [--bytes-mib=N] [--iterations=N] "
              "[--thp=default|nohuge|huge|all] "
              "[--reclaim=none|pageout]\n",
              arguments[0]);
      return 2;
    }
  }

  if (bytes_mib > SIZE_MAX / (UINT64_C(1) << 20U)) {
    return 2;
  }
  const size_t bytes = (size_t)(bytes_mib * (UINT64_C(1) << 20U));
  printf("configuration,page_size=%zu,bytes=%zu,iterations=%" PRIu64
         ",reclaim=%s\n",
         nalloc_system_page_size(), bytes, iterations,
         nalloc_discard_reclaim_mode_name(reclaim));

  const nalloc_discard_mode modes[] = {
      NALLOC_DISCARD_RETAIN,
      NALLOC_DISCARD_LAZY,
      NALLOC_DISCARD_EAGER,
  };
  for (size_t thp_index = 0U; thp_index < thp_count; ++thp_index) {
    for (size_t mode_index = 0U; mode_index < sizeof(modes) / sizeof(modes[0]);
         ++mode_index) {
      discard_summary summary = {0};
      for (uint32_t sample = 0U; sample < (uint32_t)iterations; ++sample) {
        const discard_sample_config config = {
            .bytes = bytes,
            .thp = thp_modes[thp_index],
            .mode = modes[mode_index],
            .reclaim = reclaim,
        };
        if (!measure_sample(config, sample, &summary)) {
          return 1;
        }
      }
      print_summary(thp_modes[thp_index], modes[mode_index], reclaim, &summary);
    }
  }
  return 0;
}
