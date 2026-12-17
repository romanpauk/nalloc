//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

/* Checks that no slot is handed out twice: every live object holds its own
 * random id, which is verified after allocation and again before each free, in
 * the order given by mode (0 in order, 1 shuffled, 2 reversed, 3 shuffled with
 * varying sizes).
 *
 *   cc -O2 -o duplicates experiments/duplicates.c
 *   LD_PRELOAD=libnalloc.so ./duplicates COUNT MODE SIZE ROUNDS
 *   for size in 16 24 48 64 100 176 256 512 1000; do for mode in 0 1 2 3; do
 *     LD_PRELOAD=... ./duplicates 200000 $mode $size 6; done; done   # prints
 * ok
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint64_t rng = 88172645463325252ull;
static uint64_t rnd(void) {
  rng ^= rng << 13;
  rng ^= rng >> 7;
  rng ^= rng << 17;
  return rng;
}
int main(int argc, char **argv) {
  long N = atol(argv[1]);
  int mode = atoi(argv[2]);
  size_t sz = (size_t)atol(argv[3]);
  int rounds = atoi(argv[4]);
  void **p = calloc(N, sizeof *p);
  uint64_t *id = calloc(N, 8);
  for (int r = 0; r < rounds; r++) {
    for (long i = 0; i < N; i++) {
      p[i] = malloc(sz + (mode == 3 ? rnd() % 40 : 0));
      *(uint64_t *)p[i] = id[i] = rnd();
    }
    for (long i = 0; i < N; i++)
      if (*(uint64_t *)p[i] != id[i]) {
        printf("CORRUPT at %ld round %d\n", i, r);
        return 1;
      }
    long *perm = malloc(N * sizeof(long));
    for (long i = 0; i < N; i++)
      perm[i] = i;
    if (mode == 1 || mode == 3)
      for (long i = N - 1; i > 0; i--) {
        long j = rnd() % (i + 1);
        long t = perm[i];
        perm[i] = perm[j];
        perm[j] = t;
      }
    if (mode == 2)
      for (long i = 0; i < N / 2; i++) {
        long t = perm[i];
        perm[i] = perm[N - 1 - i];
        perm[N - 1 - i] = t;
      }
    for (long k = 0; k < N; k++) {
      long i = perm[k];
      if (*(uint64_t *)p[i] != id[i]) {
        printf("CORRUPT before free %ld round %d\n", i, r);
        return 1;
      }
      free(p[i]);
    }
    free(perm);
  }
  puts("ok");
}
