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

/* Memory of many threads with little data each: every thread allocates and
 * frees batches of objects in five small sizes, then waits until all have,
 * then exits. Reports resident memory above the start while the threads are
 * alive, after they exit, and 300 ms and two large allocations later, and the
 * huge pages the process holds then, so an allocator whose memory outgrows
 * what the threads used, or outlives them, shows up.
 *
 * usage: thread_probe threads batch */
enum { ROUNDS = 12 };

static int batch;
static pthread_barrier_t done, stop;

static double resident_mb(void) {
  long pages = 0, resident = 0;
  FILE *file = fopen("/proc/self/statm", "r");
  if (file != NULL) {
    if (fscanf(file, "%ld %ld", &pages, &resident) != 2) {
      resident = 0;
    }
    fclose(file);
  }
  return (double)resident * (double)sysconf(_SC_PAGESIZE) / (1 << 20);
}

static double huge_mb(void) {
  long kb = 0;
  char line[256];
  FILE *file = fopen("/proc/self/smaps_rollup", "r");
  while (file != NULL && fgets(line, sizeof line, file) != NULL &&
         sscanf(line, "AnonHugePages: %ld kB", &kb) != 1) {
  }
  if (file != NULL) {
    fclose(file);
  }
  return (double)kb / 1024;
}

static void *run(void *argument) {
  static const size_t sizes[] = {16, 32, 64, 128, 256};
  void **objects = malloc((size_t)batch * sizeof *objects);
  for (int round = 0; objects != NULL && round < ROUNDS; ++round) {
    for (size_t k = 0; k < sizeof sizes / sizeof *sizes; ++k) {
      for (int i = 0; i < batch; ++i) {
        objects[i] = malloc(sizes[k]);
        memset(objects[i], 1, sizes[k]);
      }
      for (int i = 0; i < batch; ++i) {
        free(objects[i]);
      }
    }
  }
  free(objects);
  pthread_barrier_wait(&done);
  pthread_barrier_wait(&stop);
  return argument;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s threads batch\n", argv[0]);
    return 2;
  }
  int threads = atoi(argv[1]);
  batch = atoi(argv[2]);
  if (threads < 1 || batch < 1) {
    return 2;
  }
  pthread_t *ids = calloc((size_t)threads, sizeof *ids);
  if (ids == NULL) {
    return 1;
  }
  free(malloc(16));
  double start = resident_mb();
  pthread_barrier_init(&done, NULL, (unsigned)threads + 1);
  pthread_barrier_init(&stop, NULL, (unsigned)threads + 1);
  for (int i = 0; i < threads; ++i) {
    if (pthread_create(&ids[i], NULL, run, NULL) != 0) {
      free(ids);
      return 1;
    }
  }
  pthread_barrier_wait(&done);
  double alive = resident_mb() - start;
  pthread_barrier_wait(&stop);
  for (int i = 0; i < threads; ++i) {
    pthread_join(ids[i], NULL);
  }
  double exited = resident_mb() - start;
  usleep(300000);
  for (int i = 0; i < 2; ++i) { /* as pressure_probe: past any kept run */
    char *volatile poke = malloc(20 << 20);
    poke[0] = 1;
    free((void *)poke);
  }
  double later = resident_mb() - start;
  printf("threads %d batch %d: MB above the start alive %.1f, after exit "
         "%.1f, 300 ms later %.1f, huge pages %.1f\n",
         threads, batch, alive, exited, later, huge_mb());
  free(ids);
  return 0;
}
