//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#ifndef NALLOC_BINDING_H
#define NALLOC_BINDING_H
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

/* Observation only: allocation calls remain ordinary linked libc symbols. */
static inline const char *allocation_provider(void) {
  const char *names[] = {"malloc", "free", "calloc", "realloc"};
  const char *expected = getenv("ALLOCATOR_EXPECT_LIBRARY");
  const char *provider = NULL;
  struct stat identity;
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
    Dl_info info;
    struct stat actual;
    if (dladdr(dlsym(RTLD_DEFAULT, names[i]), &info) == 0 ||
        stat(info.dli_fname, &actual) != 0) {
      fprintf(stderr, "Cannot identify %s provider\n", names[i]);
      return NULL;
    }
    if (i == 0) {
      provider = info.dli_fname;
      identity = actual;
      if (expected != NULL && stat(expected, &identity) != 0) {
        fprintf(stderr, "Cannot stat expected allocator: %s\n", expected);
        return NULL;
      }
    }
    if (actual.st_dev != identity.st_dev || actual.st_ino != identity.st_ino) {
      fprintf(stderr, "%s binds to %s; expected %s\n", names[i], info.dli_fname,
              expected == NULL ? provider : expected);
      return NULL;
    }
  }
  fprintf(stderr, "Allocation provider: %s\n", provider);
  return provider;
}
#endif
