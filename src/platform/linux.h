//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

enum { MEM_PAGE_SIZE = 4096 };
#define mem_advise_huge(p, n) madvise(p, n, MADV_HUGEPAGE)
#define mem_advise_small(p, n) madvise(p, n, MADV_NOHUGEPAGE)
#define mem_decommit_pages(p, n) madvise(p, n, MADV_DONTNEED)
#include "posix.h"
