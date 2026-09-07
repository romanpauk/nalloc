#ifndef NALLOC_TEST_CHECK_H
#define NALLOC_TEST_CHECK_H

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

static void check(bool condition, const char *expression, int line) {
  if (!condition) {
    fprintf(stderr, "%s:%d: %s\n", __FILE__, line, expression);
    abort();
  }
}

#define CHECK(condition) check((condition), #condition, __LINE__)

#endif
