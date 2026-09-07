#ifndef NALLOC_TEST_CHECK_H
#define NALLOC_TEST_CHECK_H
#include "cases.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

static void check(bool condition, const char *expression, const char *file,
                  int line) {
  if (!condition) {
    fprintf(stderr, "%s:%d: %s\n", file, line, expression);
    abort();
  }
}

#define CHECK(condition) check((condition), #condition, __FILE__, __LINE__)

#endif
