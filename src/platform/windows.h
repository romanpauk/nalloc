//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#if !defined(_M_X64) && !defined(_M_ARM64)
#error Windows requires x86-64 or ARM64
#endif
#include <errno.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

/* MSVC's cl: the GCC extensions the source uses, in its terms. */
#include <intrin.h>
#pragma warning(disable : 4068) /* the GCC pragmas */
#define __attribute__(x) MSVC_ATTRIBUTE x
#define MSVC_ATTRIBUTE(x) MSVC_##x
#define MSVC_noinline __declspec(noinline)
#define MSVC_always_inline __forceinline
#define MSVC_cold
#define __asm__(...) /* a register barrier: none */
#define __builtin_expect(x, v) (x)
#define __builtin_unreachable() __assume(0)
#define __builtin_popcountll(x) ((int)__popcnt64(x))
#define __builtin_ctzll(x) msvc_ctz(x)
#define __builtin_clzll(x) (63 ^ msvc_bsr(x))
#define __builtin_mul_overflow(a, b, product) msvc_mul(a, b, product)
static __forceinline int msvc_ctz(uint64_t x) {
  unsigned long i;
  _BitScanForward64(&i, x);
  return (int)i;
}
static __forceinline int msvc_bsr(uint64_t x) {
  unsigned long i;
  _BitScanReverse64(&i, x);
  return (int)i;
}
static __forceinline bool msvc_mul(size_t a, size_t b, size_t *product) {
#ifdef _M_ARM64
  *product = a * b;
  return __umulh(a, b) != 0;
#else
  uint64_t high;
  *product = _umul128(a, b, &high);
  return high != 0;
#endif
}
/* Relaxed loads and stores of words that other threads read: plain moves. */
#define __ATOMIC_RELAXED 0
#define __atomic_load_n(p, order)                                              \
  _Generic(*(p), uint64_t: msvc_load64, uint32_t: msvc_load32)(p)
#define __atomic_store_n(p, v, order)                                          \
  _Generic(*(p), uint64_t: msvc_store64, uint32_t: msvc_store32)(p, v)
static __forceinline uint64_t msvc_load64(const volatile uint64_t *p) {
  return (uint64_t)__iso_volatile_load64((const volatile int64_t *)p);
}
static __forceinline uint32_t msvc_load32(const volatile uint32_t *p) {
  return (uint32_t)__iso_volatile_load32((const volatile int32_t *)p);
}
static __forceinline void msvc_store64(volatile uint64_t *p, uint64_t v) {
  __iso_volatile_store64((volatile int64_t *)p, (int64_t)v);
}
static __forceinline void msvc_store32(volatile uint32_t *p, uint32_t v) {
  __iso_volatile_store32((volatile int32_t *)p, (int32_t)v);
}

#define NEEDS_EXPLICIT_COMMIT 1
#define HAS_FORK 0
enum { SPLIT_DENSE_REGION = 0, SET_KEY_BEFORE_PUBLISH = 1 };
enum { MEM_PAGE_SIZE = 4096 };
#define mem_advise_huge(p, n) ((void)0)
#define mem_commit(p, n)                                                       \
  (VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE) != NULL)
#define mem_decommit_pages(p, n) (!VirtualFree(p, n, MEM_DECOMMIT))
#define mem_discard(p, n) DiscardVirtualMemory(p, n)
#define mem_release(p, n) VirtualFree(p, 0, MEM_RELEASE)
#define monotonic_ms GetTickCount64

/* NULL and ENOMEM if the reservation fails. */
static inline void *mem_reserve(size_t n) {
  void *p = VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_READWRITE);
  if (p == NULL) {
    errno = ENOMEM;
  }
  return p;
}

/* A thread's key: a fiber-local slot, whose callback runs at thread exit. */
typedef DWORD thread_key_t;
typedef INIT_ONCE thread_once_t;
#define THREAD_ONCE_INIT INIT_ONCE_STATIC_INIT
#define thread_key_delete FlsFree
#define thread_key_get FlsGetValue
#define thread_key_set FlsSetValue
static inline BOOL CALLBACK init_once_callback(INIT_ONCE *once, void *run,
                                               void **out) {
  (void)once, (void)out;
  (*(void (**)(void))run)();
  return TRUE;
}
#define thread_once(once, run)                                                 \
  InitOnceExecuteOnce(once, init_once_callback, &(void (*)(void)){run}, NULL)

/* At process exit the other threads have been ended wherever they were, and an
 * exit could wait for one of them: then the thread leaves what it holds. */
void heap_exit(void *argument);
static inline void WINAPI fls_exit_callback(void *t) {
  BOOLEAN(WINAPI * ending)(void) =
      (BOOLEAN(WINAPI *)(void))(void (*)(void))GetProcAddress(
          GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress");
  if (ending == NULL || !ending()) {
    heap_exit(t);
  }
}

/* EAGAIN if no slot is left. The callback is in the module that holds nalloc,
 * which stays loaded from then on. */
static inline int thread_key_create(thread_key_t *key,
                                    void (*callback)(void *)) {
  HMODULE self;
  (void)callback;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_PIN,
                          (LPCWSTR)(uintptr_t)fls_exit_callback, &self)) {
    return EAGAIN;
  }
  return (*key = FlsAlloc(fls_exit_callback)) == FLS_OUT_OF_INDEXES ? EAGAIN
                                                                    : 0;
}
