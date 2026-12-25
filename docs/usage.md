# Using nalloc

nalloc has two interfaces. `libnalloc.so` replaces the malloc family and C++
`operator new` and `operator delete` through symbol interposition with
`LD_PRELOAD`, on Linux and FreeBSD. The static library `nheap` provides the
explicit heap API declared in
[include/nalloc/nalloc.h](../include/nalloc/nalloc.h), on Linux, macOS,
FreeBSD and Windows ([Platforms](#platforms)).

[Design](design.md) describes the internal structure.

## Preloading

Build the `release` preset and start the program with `LD_PRELOAD`:

```sh
cmake --preset release
cmake --build --preset release
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

[src/preload.map](../src/preload.map) restricts the dynamic symbol table of
`libnalloc.so` to these functions:

- `malloc`, `free`, `calloc` and `realloc`;
- `aligned_alloc`, `memalign`, `posix_memalign`, `valloc` and `pvalloc`;
- `malloc_usable_size`, `cfree`, `free_sized` and `free_aligned_sized`;
- C++ `operator new` and `operator delete`, as described in
  [C++ new and delete](#c-new-and-delete).

All of them allocate from the process heap. The explicit heap API is not
exported, so a preloaded program cannot call it.

FreeBSD's libc also exports the jemalloc API of `<malloc_np.h>`: `mallocx`,
`rallocx`, `xallocx`, `sallocx`, `dallocx`, `sdallocx`, `nallocx`, the
`mallctl` functions and `malloc_stats_print`. `libnalloc.so` does not replace
them, so they keep using jemalloc. A pointer from the malloc family must not
be passed to them, and a pointer from them must not be passed to `free` or
`realloc`. `reallocarray` and `reallocf` call `realloc` and `free`, so they use
nalloc.

## Linking on Linux and FreeBSD

When building an application with CMake, link the `nalloc` target
to make `libnalloc.so` a runtime dependency of the executable.

```cmake
add_subdirectory(path/to/nalloc)
target_link_libraries(your_program PRIVATE nalloc)
```

The executable uses the same allocation entry points as a preloaded program.
Keep `libnalloc.so` on the runtime library search path when distributing it.
If the linker uses `--as-needed` and all allocation calls come from shared
dependencies, keep the nalloc dependency with `--no-as-needed`. The
jemalloc-specific API on FreeBSD retains the ownership rules described above.

## The heap size

The process heap reserves a fixed range of virtual address space at the
first allocation. The `NALLOC_HEAP_SIZE` environment variable sets the size
of that range:

```sh
NALLOC_HEAP_SIZE=64G \
  LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

| Property | Value |
|---|---|
| Format | A decimal number of bytes, optionally followed by `K`, `M`, `G` or `T` for powers of 1024. Only upper-case suffixes are recognized. |
| Range | 1 MiB to 128 TiB. The size is rounded up to a multiple of 64 KiB. |
| Default | 256 GiB. If the `mmap` of that size fails, the size is halved until the mapping succeeds, down to 1 GiB. |
| Invalid value | A size outside the range leaves the process without a heap, and every allocation fails. A value that does not start with a digit is treated as unset. |

The reservation is an anonymous mapping, `MAP_NORESERVE` on Linux. Physical
pages are allocated on first access. The mapping counts against the virtual
address space and `RLIMIT_AS`, not against RSS.

The size is a hard limit on the memory that the heap can allocate. When an
allocation finds no free blocks, the calling thread releases its cached
slots, its spare large run and its empty spans to the block pool, and
retries. Idle memory cached by other threads still counts against the size.
If the request still does not fit, `malloc` returns `NULL` and sets `errno`
to `ENOMEM`, and `operator new` throws `std::bad_alloc`.

## The explicit heap API

[include/nalloc/nalloc.h](../include/nalloc/nalloc.h) declares the opaque type
`nalloc_heap` and functions that operate on a given heap. A **heap** is a single
reservation of address space with its own size limit. The heap is partitioned
into **spans**. Each span is owned by one thread and divided into **slots** of
one size class. Each allocation occupies one slot, or a run of blocks for large
sizes.

Include `<nalloc/nalloc.h>` and link the static library `libnheap.a`
(CMake target `nheap`), which exports `include/` as its public include
directory. C++ code includes the header inside `extern "C"`, as
[tests/support.h](../tests/support.h) does.

```c
#include <nalloc/nalloc.h>

#include <stdio.h>
#include <string.h>

int main(void) {
  nalloc_heap *heap = nalloc_heap_create(64 << 20); /* at most 64 MiB */
  if (heap == NULL) {
    return 1;
  }
  char *text = nalloc_heap_alloc(heap, 100);
  if (text == NULL) {
    return 1;
  }
  strcpy(text, "hello");
  char *longer = nalloc_heap_realloc(heap, text, 4000);
  if (longer != NULL) {
    text = longer;
  }
  printf("%s, %zu bytes\n", text, nalloc_heap_usable_size(heap, text));
  nalloc_heap_free(heap, text);
  /* This thread registered with its first allocation. */
  nalloc_heap_detach(heap);
  nalloc_heap_destroy(heap); /* unmaps everything the heap holds */
  return 0;
}
```

### General semantics

These rules apply to every function:

- A `NULL` heap argument selects the **process heap**. The process heap is
  initialized by its first allocation and exists until process exit. It
  serves `malloc` in `libnalloc.so`. Every function except `nalloc_heap_destroy`
  and `nalloc_heap_reset` accepts `NULL`.
- Every allocation is aligned to 16 bytes.
- Any thread may free an allocation. The caller passes the heap that the
  allocation came from, and frees each allocation exactly once.
- A thread **registers** with a heap at its first allocation from it.
  Registration claims a per-thread area (see [Limits](#limits)). At thread
  exit or `nalloc_heap_detach`, the thread releases its empty spans to the heap
  and leaves its other spans orphaned, for other threads of the heap to
  adopt.
- Each thread keeps a per-class **cache** of its most recently freed slots
  and reuses them first, in LIFO order.
- Unless stated otherwise, every function that fails sets `errno` to
  `ENOMEM`.
- Unless stated otherwise, every function is thread-safe: any number of
  threads can call it concurrently on the same heap.

### nalloc_heap_create

```c
nalloc_heap *nalloc_heap_create(size_t size);
```

Reserves `size` bytes of virtual address space, rounded up to a multiple of
64 KiB, and returns a new heap. Windows commits the header and block bitmap
at creation. The heap never holds more than `size` bytes of allocations.

- **Parameters:** `size` from 1 MiB to 128 TiB, or 0. A size of 0 reserves
  16 GiB, or, if that mapping fails, the largest size that maps, halved
  down to 1 GiB.
- **Returns:** the new heap, or `NULL` on failure.
- **Errors:** `EINVAL` if `size` is nonzero and below 1 MiB or above
  128 TiB. `ENOMEM` if the reservation or initial commit fails. `EAGAIN` if a
  thread-specific key is unavailable.
- **Thread safety:** thread-safe. Each call creates an independent heap.
- **Lifetime:** the heap and every allocation from it remain valid until
  `nalloc_heap_destroy` succeeds.

A separate heap gives one component of a program its own size limit, and
lets it release everything the component allocated in a single call.
A thread that fills a heap, drops its contents and fills it again calls
`nalloc_heap_reset` between rounds instead of destroying and creating the heap.

### nalloc_heap_destroy

```c
bool nalloc_heap_destroy(nalloc_heap *heap);
```

Unmaps the heap, including its metadata and every allocation in it.

- **Preconditions:** `heap` comes from `nalloc_heap_create`. It is not `NULL`;
  the process heap cannot be destroyed. No thread is registered with the heap,
  including the calling thread: every thread that allocated from it has exited
  or called `nalloc_heap_detach`. No other call on the heap is in progress.
- **Returns:** `true` on success. `false` if a thread is still registered;
  the heap then stays usable.
- **Errors:** `EBUSY` if a thread is still registered.
- **Thread safety:** not safe concurrently with any other call on the same
  heap.
- **Lifetime:** live allocations are not checked. On success, every pointer
  into the heap and the heap pointer itself become invalid.

### nalloc_heap_alloc

```c
void *nalloc_heap_alloc(nalloc_heap *heap, size_t size);
```

Allocates `size` bytes.

- **Returns:** a pointer aligned to 16 bytes, or `NULL` on failure. A
  request for 0 bytes returns the smallest slot, not `NULL`.
- **Errors:** `ENOMEM` if the heap has no room, or if the calling thread
  cannot register.
- **Thread safety:** thread-safe. The first call in a thread registers the
  thread with the heap.
- **Ownership:** the caller owns the allocation until `nalloc_heap_free`,
  `nalloc_heap_realloc` or `nalloc_heap_destroy`.

### nalloc_heap_aligned_alloc

```c
void *nalloc_heap_aligned_alloc(nalloc_heap *heap, size_t alignment,
                                size_t size);
```

Allocates `size` bytes aligned to `alignment`.

- **Preconditions:** `alignment` is a nonzero power of two, at most 1 GiB
  and at most the heap's size.
- **Returns:** the aligned pointer, or `NULL` on failure.
- **Errors:** `EINVAL` if `alignment` is zero or not a power of two.
  `ENOMEM` if it exceeds 1 GiB or the heap's size, or if the heap has no
  room.
- **Thread safety:** thread-safe.

[Alignment](#alignment) describes the space overhead of aligned requests.

### nalloc_heap_calloc

```c
void *nalloc_heap_calloc(nalloc_heap *heap, size_t count, size_t size);
```

Allocates `count * size` bytes, zero-initialized.

- **Returns:** the pointer, or `NULL` on failure.
- **Errors:** `ENOMEM` if `count * size` overflows `size_t`, or if the heap
  has no room.
- **Thread safety:** thread-safe.

### nalloc_heap_realloc

```c
void *nalloc_heap_realloc(nalloc_heap *heap, void *pointer, size_t size);
```

Resizes an allocation and returns its new address.

- **Preconditions:** `pointer` is `NULL` or the start of a live allocation
  of `heap`.
- **Returns:** the address of the resized allocation, or `NULL` if `size`
  is 0 or the move fails.
- **Errors:** `ENOMEM` if the move fails. The original allocation is then
  unchanged and remains owned by the caller.
- **Thread safety:** thread-safe. Any thread can resize any allocation of
  the heap.

The behavior depends on the arguments:

- A `NULL` pointer allocates, like `nalloc_heap_alloc`.
- A size of 0 frees the allocation and returns `NULL`.
- Growth within the current capacity keeps the pointer.
- A shrink keeps the pointer, unless the new size is below a quarter of the
  capacity and at least 1 KiB smaller. The object then moves to a slot of
  the new size.
- A large allocation, above 512 KiB, that shrinks releases its tail blocks
  to the block pool in place, as long as the new size stays above 32 KiB.
- Growth beyond the capacity extends the object in place if the memory
  after it is free. Otherwise the object is allocated anew, copied, and
  the old allocation is freed.

### nalloc_heap_usable_size

```c
size_t nalloc_heap_usable_size(nalloc_heap *heap, const void *pointer);
```

- **Preconditions:** `pointer` is `NULL` or the start of a live allocation
  of `heap`.
- **Returns:** the capacity of the allocation, which can exceed the
  requested size. The caller can use the whole capacity. Returns 0 for
  `NULL`.
- **Thread safety:** thread-safe.

### nalloc_heap_free

```c
void nalloc_heap_free(nalloc_heap *heap, void *pointer);
```

Frees an allocation.

- **Preconditions:** `pointer` is `NULL` or the start of a live allocation
  of `heap`. `NULL` is ignored.
- **Thread safety:** thread-safe. Any thread can free any allocation of the
  heap. A free by a thread that does not own the span is a remote free.

### nalloc_heap_collect

```c
void nalloc_heap_collect(nalloc_heap *heap);
```

Releases the idle memory of the calling thread to the heap: its cached
slots, its spare large run and its empty spans. It also adopts the spans
that exited threads orphaned. The caches of other threads are unaffected.
For a thread that is not registered with the heap, the call has no effect.

- **Thread safety:** thread-safe. Affects only the calling thread's state.

A thread that stops allocating for a long time without exiting keeps its
cached slots. Such a thread calls `nalloc_heap_collect` to release them.

### nalloc_heap_retain

```c
void nalloc_heap_retain(nalloc_heap *heap, size_t milliseconds);
```

Performs `nalloc_heap_collect`, then sets the **retention delay** of the heap:
the time a free block stays committed before its pages are released to the
kernel. It then releases the blocks that have already been free for that long.

- **Parameters:** `milliseconds` is the delay. The default is 20 ms.
  `SIZE_MAX` retains free blocks indefinitely. 0 releases every free block
  immediately.
- **Thread safety:** the collection affects only the calling thread. The
  delay is a single heap-wide value, read and written atomically without
  locking; of concurrent calls, the last to write it sets it.

The delay persists. After `nalloc_heap_retain(heap, 0)`, the heap releases free
blocks without delay. [Releasing pages to the
kernel](#releasing-pages-to-the-kernel) describes when the release happens.

### nalloc_heap_reset

```c
bool nalloc_heap_reset(nalloc_heap *heap);
```

Frees every allocation of the heap at once. The heap keeps its reservation,
its size, its retention delay and its thread-specific key, and the calling
thread stays registered. The memory that was in use becomes free blocks, as if
each allocation had been freed at this call, and follows the retention delay:
it stays committed for the delay and is then released to the kernel (see
[Releasing pages to the kernel](#releasing-pages-to-the-kernel)). Allocations
after the call open their spans again.

- **Preconditions:** `heap` comes from `nalloc_heap_create`. No thread other
  than the caller is registered with the heap: every other thread that
  allocated from it has exited or called `nalloc_heap_detach`. No other call
  on the heap is in progress. The caller may be registered or not.
- **Returns:** `true` on success. `false` if the call is refused; the heap
  then stays unchanged.
- **Errors:** `EINVAL` if `heap` is `NULL`; the process heap cannot be reset.
  `EBUSY` if a thread other than the caller is registered.
- **Thread safety:** not safe concurrently with any other call on the same
  heap, as for `nalloc_heap_destroy`.
- **Lifetime:** live allocations are not checked. On success, every pointer
  into the heap becomes invalid; the heap pointer stays valid.
- **Cost:** it grows with the blocks the heap has used so far, the size classes
  the caller has touched and the slots the caller's caches hold. It does not
  grow with the size of the heap. The heap does not give back the highest
  address it has used, so a later round on a large heap can lay out its spans
  differently from a fresh heap.

A thread that repeatedly creates a heap, fills it and drops it calls
`nalloc_heap_reset` once per round, and `nalloc_heap_destroy` when it is done.
A new heap pays for its reservation, for the first touch of its metadata and
data pages, and for registering the thread, and destroying it unmaps all of
them. A reset heap pays none of these again: the blocks a reset frees stay
committed for the retention delay, so a round that starts within the delay
reuses pages that are already resident. For short-lived heaps, keep one heap
per thread, or a small pool, and reset it after each use; if rounds are further
apart than the delay, `nalloc_heap_retain` lengthens it.

### nalloc_heap_detach

```c
bool nalloc_heap_detach(nalloc_heap *heap);
```

Unregisters the calling thread from the heap, with the same effect as
thread exit. The thread releases its cached slots and empty spans, and
leaves its other spans orphaned for other threads to adopt. A later
allocation registers the thread again. For a thread that is not
registered, the call has no effect.

- **Returns:** `true` on success. On Windows, `false` with `ENOMEM` if the
  thread's registration could not be cleared.
- **Thread safety:** thread-safe. Affects only the calling thread's state.

A thread calls `nalloc_heap_detach` before `nalloc_heap_destroy`, before
`nalloc_heap_reset` by another thread, or when it no longer uses a heap but
keeps running.

## Releasing pages to the kernel

A heap's address space is partitioned into **blocks** of 64 KiB, and every
span consists of whole blocks. When a span becomes empty, its blocks return
to the heap's block pool. A free block stays committed for the retention
delay, 20 ms by default, so that a burst of frees followed by allocations
does not cause page faults. After the delay, nalloc releases the block's
pages with `madvise(MADV_DONTNEED)` on Linux, a fresh anonymous mapping
(`mmap` with `MAP_FIXED`) on macOS and FreeBSD, or `VirtualFree(MEM_DECOMMIT)`
on Windows. The address range stays reserved. A released block that is reused
faults its pages in again on first access and reads as zero.

nalloc has no timer and no background thread. The check for expired blocks
runs when blocks return to the pool, at most once per quarter of the delay.
An idle process therefore keeps its free blocks resident until a later free
returns blocks to the pool. One case is handled without waiting: a thread
that releases at least eight blocks (512 KiB) at exit releases all free
blocks of the heap to the kernel immediately, because no later free is
guaranteed.

These rules also affect RSS:

- Each thread keeps the last large run it freed, up to 8 MiB, as a spare
  for its next request of the same size.
- On Linux, part of the heap is advised for transparent huge pages
  (`MADV_HUGEPAGE`). Free blocks in that part are released only in whole
  huge pages on POSIX.
- Free slots of two pages and more, 8 KiB with 4 KiB pages, release their
  pages while the rest of their span is in use.
- A thread that stops allocating without exiting keeps its cached slots
  until other activity in the heap collects them. `nalloc_heap_collect` releases
  them immediately.
- The blocks that `nalloc_heap_reset` frees wait for the delay like any other
  free block.

`nalloc_heap_retain` changes the delay of a heap. Under `LD_PRELOAD`, the delay
is fixed at 20 ms, because `libnalloc.so` does not export `nalloc_heap_retain`.

## C++ new and delete

`libnalloc.so` defines the scalar and array forms of `operator new` and
`operator delete` (`_Znwm`, `_Znam`, `_ZdlPv`, `_ZdaPv`), and the sized
forms of `operator delete` (`_ZdlPvm`, `_ZdaPvm`). They share the code paths
of `malloc` and `free`, without the wrappers of the C++ library (libstdc++
on Linux, libc++ on FreeBSD). When an allocation fails, `operator new` calls
the next definition of `_Znwm` in symbol lookup order, normally the C++
library's, which runs the new-handler and throws `std::bad_alloc`.

The aligned and `nothrow` forms are not replaced. The C++ library implements
them on top of the malloc family, so they still allocate from nalloc.

## Alignment

Every allocation is aligned to 16 bytes. `aligned_alloc`, `memalign`,
`posix_memalign` and `nalloc_heap_aligned_alloc` accept any power of two up to
1 GiB. `posix_memalign` also requires at least `sizeof(void *)` and returns
`EINVAL` otherwise. `valloc` and `pvalloc` align to the page size, and
`pvalloc` rounds the size up to a multiple of the page size.

An aligned request can occupy more memory than its size. For alignments up
to 64 KiB, the size is rounded up to a multiple of the alignment. The base
of a heap smaller than 1 GiB is aligned only to the largest power of two
that does not exceed its size, and no allocation in it has a larger
alignment.

## Fork

The process heap registers a `pthread_atfork` child handler. In the child,
only the thread that called `fork` exists. The handler reclaims the spans
of the other threads, so that the child can reuse their memory. Only the
slots those threads had cached or were just giving back and their spare large
runs remain allocated in the child.

Heaps created by `nalloc_heap_create` have no fork handler. In the child, the
memory that other threads held in such a heap remains allocated.

## Platforms

The explicit heap API and process heap are available on all four platforms.

| | Linux | macOS | FreeBSD | Windows |
|---|---|---|---|---|
| `libnalloc.so` and `LD_PRELOAD` | yes | no | yes | no |
| Reservation | `MAP_NORESERVE` | anonymous mapping | anonymous mapping | `VirtualAlloc(MEM_RESERVE)` |
| Release of free blocks | `madvise(MADV_DONTNEED)` | fresh anonymous mapping | fresh anonymous mapping | `VirtualFree(MEM_DECOMMIT)` |
| Huge-page advice | `MADV_HUGEPAGE`, `MADV_NOHUGEPAGE` | none | none | none |
| Page size and smallest trimmable slot | 4 KiB, 8 KiB | 16 KiB, 32 KiB on arm64 and 4 KiB, 8 KiB on x86_64 | 4 KiB, 8 KiB | 4 KiB, 8 KiB |

Windows allocation can fail when the system's commit limit is reached, even
with room in the reservation. The retention clock has the granularity of
`GetTickCount64`. Call the allocator from Windows threads, outside fibers.

## Limits

- nalloc requires 64-bit Linux, macOS or FreeBSD with lock-free 64-bit atomics,
  or Windows on x86_64 with POPCNT or arm64.
- A heap's size is fixed at creation, between 1 MiB and 128 TiB.
- A single allocation is at most 1 TiB. The limit applies only in larger
  heaps.
- Alignment is at most 1 GiB, and at most the heap's size.
- `nalloc_heap_destroy` does not check for live allocations.
- Every span occupies at least 64 KiB of address space. A process with many
  threads and many size classes in use reserves more address space than it
  touches.
- Each registration of a thread with a heap claims one of at most 65,536
  per-thread areas, each about 38 MiB of address space. An allocation fails
  in a thread that finds no free area. If the address space is limited, for
  example by `ulimit -v`, to fewer than 64 areas, no allocation succeeds.
- Only the process heap is repaired after `fork`.

[Design](design.md#limits) lists the limits of the internal structure.
