//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The memory each thread costs when it allocates a little and keeps it. Every
 * thread allocates and writes one object of each of the first SIZES sizes,
 * then waits. Reports resident memory per thread above the start at four
 * points: while the threads hold their objects (alive), after a pause and two
 * large allocations (settled: what the allocator cannot give back while the
 * thread lives), after the threads exit, and again after a pause and two
 * large allocations. SIZES 0 is the control: the stack, thread-local storage
 * and kernel cost that every allocator pays.
 *
 * usage: floor_probe threads sizes */
enum { MAX_SIZES = 10 };

static const size_t sizes[MAX_SIZES] = {16,  32,  48,  64,   96,
                                        128, 256, 512, 1024, 4096};
static int count;
static pthread_barrier_t done, stop;

static long resident_kb(void) {
  long pages = 0, resident = 0;
  FILE *file = fopen("/proc/self/statm", "r");
  if (file != NULL) {
    if (fscanf(file, "%ld %ld", &pages, &resident) != 2) {
      resident = 0;
    }
    fclose(file);
  }
  return resident * sysconf(_SC_PAGESIZE) / 1024;
}

static void *run(void *argument) {
  void *objects[MAX_SIZES];
  for (int i = 0; i < count; ++i) {
    objects[i] = malloc(sizes[i]);
    memset(objects[i], 1, sizes[i]);
  }
  pthread_barrier_wait(&done);
  pthread_barrier_wait(&stop);
  for (int i = 0; i < count; ++i) {
    free(objects[i]);
  }
  return argument;
}

/* Two large allocations, as pressure_probe: past any kept run. Done once
 * before the start too, so that what the allocator keeps of them is not
 * counted against the threads. */
static void poke(void) {
  for (int i = 0; i < 2; ++i) {
    char *volatile block = malloc(20 << 20);
    block[0] = 1;
    free((void *)block);
  }
}

static void settle(void) {
  usleep(300000);
  poke();
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s threads sizes\n", argv[0]);
    return 2;
  }
  int threads = atoi(argv[1]);
  count = atoi(argv[2]);
  if (threads < 1 || count < 0 || count > MAX_SIZES) {
    return 2;
  }
  pthread_t *ids = calloc((size_t)threads, sizeof *ids);
  if (ids == NULL) {
    return 1;
  }
  poke();
  long start = resident_kb();
  pthread_barrier_init(&done, NULL, (unsigned)threads + 1);
  pthread_barrier_init(&stop, NULL, (unsigned)threads + 1);
  for (int i = 0; i < threads; ++i) {
    if (pthread_create(&ids[i], NULL, run, NULL) != 0) {
      free(ids);
      return 1;
    }
  }
  pthread_barrier_wait(&done);
  long alive = resident_kb() - start;
  settle();
  long settled = resident_kb() - start;
  pthread_barrier_wait(&stop);
  for (int i = 0; i < threads; ++i) {
    pthread_join(ids[i], NULL);
  }
  long exited = resident_kb() - start;
  settle();
  long later = resident_kb() - start;
  printf("threads %d sizes %d: KiB per thread alive %.1f, settled %.1f, "
         "exited %.1f, later %.1f\n",
         threads, count, (double)alive / threads, (double)settled / threads,
         (double)exited / threads, (double)later / threads);
  free(ids);
  return 0;
}
