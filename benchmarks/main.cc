//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "../experiments/binding.h"
#include <nbench/bench.hpp>

// nalloc_bench: every case calls the standard allocation functions, so the
// allocator is chosen by the environment (LD_PRELOAD); the provider is checked
// before anything runs, listing the cases too, and recorded in the report
// context.
NBENCH_CONTEXT(+[](nbench::Context &context) {
  const char *provider = allocation_provider();
  return provider != nullptr && context.put("allocation_provider", provider);
});

NBENCH_MAIN();
