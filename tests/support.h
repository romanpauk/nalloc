//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#ifndef NALLOC_TEST_SUPPORT_H
#define NALLOC_TEST_SUPPORT_H
#include <ntest/test.hpp>
#include <string>

extern "C" {
#include <nalloc/nalloc.h>
}

// Fatal ntest assertions return from a void function. Adapt that function to
// pthread's entry signature without intercepting assertions or exceptions.
template <void (*Run)(void *)> void *run_thread(void *argument) {
  Run(argument);
  return nullptr;
}

// The page size.
size_t page_size();

// Pages of [pointer, pointer + bytes) that are resident.
size_t resident(const void *pointer, size_t bytes);

// The kernel's flags for the mapping that holds an address ("hg" when it asks
// for huge pages, "nh" when it refuses them), from /proc/self/smaps; empty if
// it cannot be read.
std::string page_flags(const void *address);

// The process's resident memory, or with mapped its address space, in KiB; -1
// if it cannot be read.
long process_kib(bool mapped);
#endif
