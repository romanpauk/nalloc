//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#ifdef __aarch64__
enum { PAGE = 16384 };
#else
enum { PAGE = 4096 };
#endif
#include "posix.h"
