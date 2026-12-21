//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

extern "C" {
#include <nalloc/nalloc.h>
}

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <new>
#include <thread>

static void check(bool passed, const char *description) {
  if (!passed) {
    std::fprintf(stderr, "%s\n", description);
    std::_Exit(EXIT_FAILURE);
  }
}

static bool uses_nalloc(const void *p, size_t size) {
  return p && nalloc_heap_usable_size(nullptr, p) >= size;
}

static struct Startup {
  char *p = _strdup("allocated before main");
  ~Startup() { std::free(p); }
} startup;

static void test_malloc() {
  check(uses_nalloc(startup.p, 22), "startup strdup must use nalloc");
  check(std::strcmp(startup.p, "allocated before main") == 0, "startup data");
  void *p = std::malloc(71);
  check(uses_nalloc(p, 71), "malloc must use nalloc");
  std::memset(p, 42, 71);
  check(_msize(p) == nalloc_heap_usable_size(nullptr, p), "_msize");
  check(_expand(p, 71) == p, "_expand preserves the address");
  check(_expand(p, 4000) == nullptr && errno == ENOMEM,
        "_expand fails without moving the allocation");
  auto *q = static_cast<unsigned char *>(std::realloc(p, 4000));
  check(uses_nalloc(q, 4000) && q[70] == 42, "realloc preserves data");
  p = _recalloc(q, 2, 4000);
  check(uses_nalloc(p, 8000), "_recalloc must use nalloc");
  check(static_cast<unsigned char *>(p)[7999] == 0, "_recalloc clears growth");
  std::thread([p] { std::free(p); }).join();
  auto *zero = static_cast<unsigned char *>(std::calloc(53, 17));
  check(uses_nalloc(zero, 901) && zero[900] == 0, "calloc clears data");
  std::free(zero);
}

static void test_aligned() {
  void *p = _aligned_offset_malloc(257, 256, 7);
  check(p && (reinterpret_cast<uintptr_t>(p) + 7) % 256 == 0, "aligned offset");
  std::memset(p, 19, 257);
  auto *q =
      static_cast<unsigned char *>(_aligned_offset_realloc(p, 4097, 256, 7));
  check(q && (reinterpret_cast<uintptr_t>(q) + 7) % 256 == 0 && q[256] == 19,
        "aligned realloc preserves data and alignment");
  check(_aligned_msize(q, 256, 7) >= 4097, "aligned msize");
  _aligned_free(q);
}

static void test_new() {
  void *p = ::operator new(23);
  check(uses_nalloc(p, 23), "operator new must use nalloc");
  ::operator delete(p, size_t{23});
  p = ::operator new[](257);
  check(uses_nalloc(p, 257), "operator new[] must use nalloc");
  ::operator delete[](p);
  auto alignment = std::align_val_t{256};
  p = ::operator new(257, alignment);
  check(reinterpret_cast<uintptr_t>(p) % 256 == 0, "aligned operator new");
  ::operator delete(p, size_t{257}, alignment);
  volatile size_t huge = size_t{1} << 50;
  errno = 0;
  check(std::malloc(huge) == nullptr && errno == ENOMEM, "malloc failure");
  check(::operator new(huge, std::nothrow) == nullptr, "nothrow new failure");
  static unsigned retries;
  auto handler = std::set_new_handler([] {
    ++retries;
    std::set_new_handler(nullptr);
  });
  try {
    (void)::operator new(huge);
    check(false, "throwing new must fail with bad_alloc");
  } catch (const std::bad_alloc &) {
  }
  std::set_new_handler(handler);
  check(retries == 1, "throwing new runs the new handler");
}

int main() {
  test_malloc();
  test_aligned();
  test_new();
}
