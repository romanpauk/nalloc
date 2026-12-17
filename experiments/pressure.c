//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

/* Allocation pressure through the standard API: a live set that grows and
 * shrinks in triangle waves, sizes from 16 B to 16 MiB, random lifetimes, and
 * one free in twenty handed to another thread. Every allocation touches one
 * byte per page. Reports CPU time, faults, and resident memory against the
 * live bytes, so an allocator that only serves presized buffers shows up.
 *
 * usage: pressure_probe threads allocations peak_mb trough_mb waves */
enum { SLOTS = 1 << 21, SHARED = 4096, PAGE = 4096 };

static int threads, waves;
static long allocations;
static double peak_mb, trough_mb;
static struct {
  _Alignas(64) atomic_long bytes;
} lanes[16];
static _Atomic(void *) shared[SHARED];
static atomic_bool finished;

typedef struct {
  void *pointer;
  size_t size;
} slot;

static double seconds(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

static long resident_mb(void) {
  long pages = 0, ignored = 0;
  FILE *file = fopen("/proc/self/statm", "r");
  if (file == NULL || fscanf(file, "%ld %ld", &ignored, &pages) != 2) {
    pages = 0;
  }
  if (file != NULL) {
    fclose(file);
  }
  return pages * (PAGE / 1024) / 1024;
}

static uint64_t next(uint64_t *state) {
  *state ^= *state << 13;
  *state ^= *state >> 7;
  *state ^= *state << 17;
  return *state;
}

static double uniform(uint64_t *state) {
  return (double)(next(state) >> 11) * (1.0 / 9007199254740992.0);
}

/* A size between 2^low and 2^high, spread evenly over the powers of two. */
static size_t log_uniform(uint64_t *state, unsigned low, unsigned high) {
  unsigned power = low + (unsigned)(next(state) % (high - low));
  return ((size_t)1 << power) + (size_t)(next(state) % ((size_t)1 << power));
}

static size_t choose_size(uint64_t *state) {
  double u = uniform(state);
  if (u < 0.70) {
    return log_uniform(state, 4, 9);
  }
  if (u < 0.95) {
    return log_uniform(state, 9, 16);
  }
  return u < 0.995 ? log_uniform(state, 16, 20) : log_uniform(state, 20, 24);
}

static void *work(void *argument) {
  uint64_t state = 88172645463325252ULL + (uint64_t)(uintptr_t)argument * 7919U;
  slot *set = calloc(SLOTS, sizeof *set);
  size_t count = 0;
  long mine = 0;
  long mine_allocations = allocations / threads;
  double target = 0;
  atomic_long *total = &lanes[(uintptr_t)argument].bytes;
  for (long i = 0; i < mine_allocations; ++i) {
    if (i % 1024 == 0) {
      double progress = (double)i / (double)mine_allocations;
      double phase = progress * waves - (double)(long)(progress * waves);
      double level = phase < 0.5 ? phase * 2 : 2 - phase * 2;
      target =
          (trough_mb + (peak_mb - trough_mb) * level) * 1048576.0 / threads;
    }
    size_t size = choose_size(&state);
    char *pointer = malloc(size);
    if (pointer == NULL) {
      fputs("allocation failed\n", stderr);
      exit(EXIT_FAILURE);
    }
    for (size_t offset = 0; offset < size; offset += PAGE) {
      pointer[offset] = 1;
    }
    pointer[size - 1] = 1;
    slot *entry = &set[count < SLOTS ? count : next(&state) % SLOTS];
    if (count < SLOTS) {
      ++count;
    } else {
      free(entry->pointer);
      mine -= (long)entry->size;
      atomic_fetch_sub_explicit(total, (long)entry->size, memory_order_relaxed);
    }
    *entry = (slot){pointer, size};
    mine += (long)size;
    atomic_fetch_add_explicit(total, (long)size, memory_order_relaxed);
    while ((double)mine > target && count > 0) {
      size_t k = next(&state) % count;
      slot victim = set[k];
      set[k] = set[--count];
      mine -= (long)victim.size;
      atomic_fetch_sub_explicit(total, (long)victim.size, memory_order_relaxed);
      if (threads > 1 && next(&state) % 20 == 0) {
        free(atomic_exchange(&shared[next(&state) % SHARED], victim.pointer));
      } else {
        free(victim.pointer);
      }
    }
  }
  for (size_t k = 0; k < count; ++k) {
    free(set[k].pointer);
  }
  free(set);
  return NULL;
}

static void *sample(void *unused) {
  (void)unused;
  double start = seconds(), ratios = 0;
  long samples = 0, peak = 0;
  for (int tick = 1; !atomic_load(&finished); ++tick) {
    usleep(100000);
    long resident = resident_mb();
    long live = 0;
    for (int i = 0; i < 16; ++i) {
      live += atomic_load_explicit(&lanes[i].bytes, memory_order_relaxed);
    }
    live >>= 20;
    peak = resident > peak ? resident : peak;
    if (live > 64) {
      ratios += (double)resident / (double)live;
      ++samples;
    }
    if (tick % 20 == 0) {
      printf("  t=%4.1fs live %5ld MB resident %5ld MB\n", seconds() - start,
             live, resident);
    }
  }
  printf("mean resident/live (live above 64 MB) %.2f, peak sampled %ld MB\n",
         samples != 0 ? ratios / (double)samples : 0.0, peak);
  return NULL;
}

int main(int argc, char **argv) {
  if (argc != 6) {
    fputs("usage: pressure_probe threads allocations peak_mb trough_mb waves\n",
          stderr);
    return EXIT_FAILURE;
  }
  threads = atoi(argv[1]);
  allocations = atol(argv[2]);
  peak_mb = atof(argv[3]);
  trough_mb = atof(argv[4]);
  waves = atoi(argv[5]);
  if (threads < 1 || threads > 16 || allocations < threads || waves < 1) {
    return EXIT_FAILURE;
  }
  long baseline = resident_mb();
  pthread_t workers[16], sampler;
  pthread_create(&sampler, NULL, sample, NULL);
  double start = seconds();
  for (int i = 0; i < threads; ++i) {
    pthread_create(&workers[i], NULL, work, (void *)(uintptr_t)i);
  }
  for (int i = 0; i < threads; ++i) {
    pthread_join(workers[i], NULL);
  }
  double wall = seconds() - start;
  for (int i = 0; i < SHARED; ++i) {
    free(atomic_load(&shared[i]));
  }
  long freed = resident_mb() - baseline;
  usleep(300000);
  for (int i = 0; i < 2; ++i) {
    char *volatile poke = malloc(20 << 20);
    poke[0] = 1;
    free((void *)poke);
  }
  long later = resident_mb() - baseline;
  atomic_store(&finished, 1);
  pthread_join(sampler, NULL);
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  printf("wall %.1fs cpu user %.1fs sys %.1fs faults %ld peak %ld MB; "
         "MB above start after everything is freed: %ld, 300 ms and one "
         "alloc/free later: %ld\n",
         wall,
         (double)usage.ru_utime.tv_sec + (double)usage.ru_utime.tv_usec * 1e-6,
         (double)usage.ru_stime.tv_sec + (double)usage.ru_stime.tv_usec * 1e-6,
         usage.ru_minflt, usage.ru_maxrss / 1024, freed, later);
  return EXIT_SUCCESS;
}
