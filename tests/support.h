#ifndef NALLOC_TEST_SUPPORT_H
#define NALLOC_TEST_SUPPORT_H
#include <ntest/test.hpp>

extern "C" {
#include "heap.h"
}

// Fatal ntest assertions return from a void function. Adapt that function to
// pthread's entry signature without intercepting assertions or exceptions.
template <void (*Run)(void *)> void *run_thread(void *argument) {
  Run(argument);
  return nullptr;
}
#endif
