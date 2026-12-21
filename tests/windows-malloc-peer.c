//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include <stdlib.h>

__declspec(dllexport) void *peer_alloc(size_t size) { return malloc(size); }
__declspec(dllexport) void peer_free(void *p) { free(p); }
