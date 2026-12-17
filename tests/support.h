//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#ifndef NALLOC_TEST_SUPPORT_H
#define NALLOC_TEST_SUPPORT_H
#include <ntest/test.hpp>

extern "C" {
#include <nalloc/nalloc.h>
}

// Fatal ntest assertions return from a void function. Adapt that function to
// pthread's entry signature without intercepting assertions or exceptions.
template <void (*Run)(void *)> void *run_thread(void *argument) {
  Run(argument);
  return nullptr;
}
#endif
