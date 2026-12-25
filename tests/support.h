//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#ifndef NALLOC_TEST_SUPPORT_H
#define NALLOC_TEST_SUPPORT_H
#include <functional>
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

// The bytes the system can still commit, or SIZE_MAX when commit is deferred
// to first touch.
size_t commit_available();

#ifdef _WIN32
// Allow only this much more commit in the current test process.
bool limit_commit(size_t extra);
#endif

// Whether the system forks; Windows does not, and the tests that fork skip.
bool forks();

// Run work in a forked child, killed after seconds unless 0: its exit status,
// what work returned, or -1 if it did not exit.
int in_child(const std::function<int()> &work, unsigned seconds = 0);

// Call hook once, when this thread next reads a clock with clock_gettime, as a
// release does before it gives blocks back. The hook must live until then. Only
// where the system forks.
void on_clock(const std::function<void()> *hook);

// Run work and call hook before each of its instructions, on this thread and in
// a signal handler; false, with nothing run, where the processor's single-step
// flag cannot be set or a sanitizer runs.
bool single_step(const std::function<void()> &work,
                 const std::function<void()> &hook);

// Limit the process's address space to bytes; false if it cannot.
bool limit_address_space(size_t bytes);

// Lock the page at an address in memory, or unlock it; false if it cannot.
bool lock_page(void *page, bool lock);
#endif
