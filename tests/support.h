#ifndef NALLOC_TEST_SUPPORT_H
#define NALLOC_TEST_SUPPORT_H
// Include C++ libraries before C's atomic macros. Clang preserves C semantics
// for _Atomic in C++, so these tests inspect the actual C representation.
#include <gtest/gtest.h>

extern "C" {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc99-extensions"
#include "heap.h"
#include "index.h"
#include "owner.h"
#include "vm.h"
#pragma clang diagnostic pop
}

// Fatal GoogleTest assertions return from a void function. Adapt that function
// to pthread's entry signature without intercepting assertions or exceptions.
template <void (*Run)(void *)> void *run_thread(void *argument) {
  Run(argument);
  return nullptr;
}
#endif
