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
#include <unistd.h>
#ifdef __FreeBSD__
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#endif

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

/* The process's resident pages; 0 if they cannot be read. */
static inline long resident_pages(void) {
#ifdef __FreeBSD__
  int name[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
  struct kinfo_proc info;
  size_t length = sizeof info;
  return sysctl(name, 4, &info, &length, NULL, 0) == 0 ? info.ki_rssize : 0;
#else
  long pages = 0, resident = 0;
  FILE *file = fopen("/proc/self/statm", "r");
  if (file != NULL && fscanf(file, "%ld %ld", &pages, &resident) != 2) {
    resident = 0;
  }
  if (file != NULL) {
    fclose(file);
  }
  return resident;
#endif
}
#endif
