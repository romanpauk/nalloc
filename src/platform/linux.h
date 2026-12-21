//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

enum { PAGE = 4096 };
#define os_huge(p, n) madvise(p, n, MADV_HUGEPAGE)
#define os_small(p, n) madvise(p, n, MADV_NOHUGEPAGE)
#define os_decommit_pages(p, n) madvise(p, n, MADV_DONTNEED)
#include "posix.h"
