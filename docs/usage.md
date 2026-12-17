# Using nalloc

nalloc can be used in two ways. A program can preload `libnalloc.so`, which
replaces the malloc family and C++ `new` and `delete`. A program can also
link the static library and call the explicit heap API in
[src/heap.h](../src/heap.h) directly.

[Design](design.md) explains how the allocator works inside.

## Preloading

Build the release preset and start the program with `LD_PRELOAD`:

```sh
cmake --preset release
cmake --build --preset release
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

`libnalloc.so` exports these functions and nothing else:

- `malloc`, `free`, `calloc` and `realloc`;
- `aligned_alloc`, `memalign`, `posix_memalign`, `valloc` and `pvalloc`;
- `malloc_usable_size`, `cfree`, `free_sized` and `free_aligned_sized`;
- C++ `operator new` and `operator delete`, as described in
  [C++ new and delete](#c-new-and-delete).

All of them use the process heap. The explicit heap API is not exported, so a
preloaded program cannot call it.

## The heap size

The process heap reserves a fixed amount of address space at the first
allocation. The `NALLOC_HEAP_SIZE` environment variable sets that size:

```sh
NALLOC_HEAP_SIZE=64G \
  LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

| Property | Value |
|---|---|
| Format | A decimal number of bytes, optionally followed by `K`, `M`, `G` or `T` for powers of 1024. Only upper-case suffixes are recognized. |
| Range | 1 MiB to 128 TiB. The size is rounded up to a multiple of 64 KiB. |
| Default | 256 GiB. If that cannot be reserved, nalloc halves the size until the reservation succeeds, down to 1 GiB. |
| Invalid value | A size outside the range leaves the process without a heap, and every allocation fails. A value that does not start with a number counts as unset. |

The reservation is address space, not memory. Nothing is committed until the
program uses it.

The size is a hard limit on what the heap hands out. When a request finds no
room, the calling thread first gives back the memory it holds idle and tries
again. Memory that other threads hold idle still counts against the size. If
the request still does not fit, `malloc` returns `NULL` and sets `errno` to
`ENOMEM`, and `operator new` throws `std::bad_alloc`.

## The explicit heap API

[src/heap.h](../src/heap.h) declares a heap type, `nalloc_heap`, and
functions that allocate from a given heap. A **heap** is one reservation of
address space with its own size limit. nalloc divides a heap into **spans**.
Each span belongs to one thread and is cut into **slots** of one size, and
each allocation is a slot.

To use the API, include `heap.h` and link the static library
`libnalloc_core.a` (the CMake target `nalloc_core`). From C++, include the
header inside `extern "C"`, as [tests/support.h](../tests/support.h) does.

```c
#include "heap.h"

#include <stdio.h>
#include <string.h>

int main(void) {
  nalloc_heap *heap = heap_create(64 << 20); /* at most 64 MiB */
  if (heap == NULL) {
    return 1;
  }
  char *text = heap_alloc(heap, 100);
  if (text == NULL) {
    return 1;
  }
  strcpy(text, "hello");
  char *longer = heap_realloc(heap, text, 4000);
  if (longer != NULL) {
    text = longer;
  }
  printf("%s, %zu bytes\n", text, heap_usable_size(heap, text));
  heap_free(heap, text);
  heap_detach(heap);  /* this thread registered with its first allocation */
  heap_destroy(heap); /* unmaps everything the heap holds */
  return 0;
}
```

These rules apply to every function:

- `NULL` as the heap selects the **process heap**. The process heap is
  created by its first allocation and lives until the process exits. It is
  the heap that serves `malloc` in `libnalloc.so`. Every function except
  `heap_destroy` accepts `NULL`.
- Allocations are aligned to 16 bytes.
- Any thread may free an allocation, but it must pass the heap that the
  allocation came from, and free it exactly once.
- A thread **registers** with a heap at its first allocation from it. When
  the thread exits or detaches, it gives back its empty spans and leaves the
  rest for other threads of the heap to take over.
- A thread **caches** the slots it freed most recently and hands them out
  again first.
- Functions that fail set `errno` to `ENOMEM`, unless stated otherwise.

### heap_create

`nalloc_heap *heap_create(size_t size)` reserves `size` bytes of address
space, rounded up to 64 KiB, and returns the new heap. It commits no memory,
and the heap never holds more than `size` bytes. A size of 0 reserves 16 GiB,
or less if that fails, down to 1 GiB. A size below 1 MiB or above 128 TiB
returns `NULL` with `EINVAL`, and a failed reservation returns `NULL` with
`ENOMEM`. Create a heap to give one part of a program its own size limit, or
to release everything that part allocated in one call.

### heap_destroy

`bool heap_destroy(nalloc_heap *heap)` unmaps the heap and everything in it.
It refuses while any thread is registered with the heap, including the
calling thread: it then returns `false`, sets `errno` to `EBUSY`, and the
heap stays usable. Every thread that allocated from the heap must exit or
call `heap_detach` first. `heap_destroy` does not check for live
allocations, so every pointer into the heap becomes invalid. It does not
accept `NULL`, and the process heap cannot be destroyed.

### heap_alloc

`void *heap_alloc(nalloc_heap *heap, size_t size)` returns `size` bytes. A
request for 0 bytes returns the smallest slot, not `NULL`. The first call in
a thread registers the thread with the heap.

### heap_aligned_alloc

`void *heap_aligned_alloc(nalloc_heap *heap, size_t alignment, size_t size)`
returns `size` bytes aligned to `alignment`. The alignment must be a nonzero
power of two, or the call fails with `EINVAL`. It must also be at most 1 GiB
and at most the heap's size, or the call fails with `ENOMEM`.

### heap_calloc

`void *heap_calloc(nalloc_heap *heap, size_t count, size_t size)` returns
`count * size` bytes set to zero. If the product overflows, it fails with
`ENOMEM`.

### heap_realloc

`void *heap_realloc(nalloc_heap *heap, void *pointer, size_t size)` changes
the size of an allocation and returns its new address:

- With a `NULL` pointer, it allocates like `heap_alloc`.
- With a size of 0, it frees the allocation and returns `NULL`.
- A request that grows within the current capacity keeps the pointer.
- A request that shrinks also keeps the pointer, unless the new size is below
  a quarter of the capacity and at least 1 KiB smaller. Then the object moves
  to a slot of its new size.
- An allocation larger than 512 KiB that shrinks gives its tail back in
  place, as long as it stays larger than 32 KiB.
- A growing object stays in place when the memory after it is free.
  Otherwise nalloc allocates, copies and frees the old allocation.
- If the move fails, it returns `NULL` and the original allocation is
  unchanged.

### heap_usable_size

`size_t heap_usable_size(nalloc_heap *heap, const void *pointer)` returns
the capacity of a live allocation, which can be larger than the size that
was requested. The whole capacity can be used. For `NULL`, it returns 0.

### heap_free

`void heap_free(nalloc_heap *heap, void *pointer)` frees an allocation from
any thread. It takes the start of a live allocation of the same heap, or
`NULL`, which it ignores.

### heap_collect

`void heap_collect(nalloc_heap *heap)` gives back what the calling thread
holds idle: its cached slots, the large allocation it kept for reuse, and its
empty spans. It also takes over spans that exited threads left behind. Other
threads keep what they hold. Call it in a thread that stops allocating for a
long time without exiting, because such a thread otherwise keeps its cached
slots.

### heap_retain

`void heap_retain(nalloc_heap *heap, size_t milliseconds)` first collects,
like `heap_collect`. It then sets how long free blocks of the heap stay
resident before they are given back to the system, and gives back the blocks
that have already been free for that long. The default is 20 ms, and
`SIZE_MAX` keeps free blocks forever. `heap_retain(heap, 0)` gives back every
free block at once. The new delay stays in effect, so after it the heap gives
back free blocks without waiting. [Returning memory to the
system](#returning-memory-to-the-system) explains when blocks go back.

### heap_detach

`bool heap_detach(nalloc_heap *heap)` unregisters the calling thread from
the heap, as thread exit does. The thread gives back its cached slots and
empty spans, and leaves its other spans for other threads to take over. It
returns `true`. A later allocation registers the thread again. Detach a
thread before `heap_destroy`, or when it is done with a heap but keeps
running.

## Returning memory to the system

A heap's address space is divided into **blocks** of 64 KiB, and every span is
made of whole blocks. When a span becomes empty, its blocks go back to the
heap's pool of free blocks. A free block stays resident for a delay, 20 ms by
default, so that a burst of frees followed by new allocations does not fault the
memory back in. After the delay, nalloc gives the block's pages back to the
system with `madvise(MADV_DONTNEED)`. The address space stays reserved, and a
block that is used again faults its pages back in one at a time.

nalloc has no timer and no background thread. The check for old blocks runs when
memory goes back to the pool, at most once per quarter of the delay. An idle
process therefore keeps what it holds until a later free returns memory to the
pool. There is one exception: a thread that gives back at least eight blocks
(512 KiB) when it exits gives the free blocks back to the system at once,
because no later free may come.

A few other rules affect resident memory:

- Each thread keeps the last large allocation it freed, up to 8 MiB, for its
  next request of the same size.
- Part of the heap uses transparent huge pages. Free blocks there go back
  only as whole huge pages.
- Free slots of 8 KiB and more can give their pages back while the rest of
  their span is still in use.
- A thread that stops allocating without exiting keeps its cached slots until
  other activity in the heap collects them. `heap_collect` gives them back
  at once.

`heap_retain` changes the delay of a heap. Through `LD_PRELOAD`, the delay is
fixed at 20 ms, because `libnalloc.so` does not export `heap_retain`.

## C++ new and delete

`libnalloc.so` defines the scalar and array forms of `operator new` and
`operator delete`, and the sized forms of `operator delete`. They use the
same code as `malloc` and `free`, without the wrappers in libstdc++. When an
allocation fails, `operator new` calls the libstdc++ version, which runs the
new handler and throws `std::bad_alloc`.

The aligned and `nothrow` forms are not replaced. libstdc++ implements them
on top of the malloc family, so they still allocate from nalloc.

## Alignment

Every allocation is aligned to 16 bytes. `aligned_alloc`, `memalign`,
`posix_memalign` and `heap_aligned_alloc` accept any power of two up to
1 GiB. `posix_memalign` also requires at least `sizeof(void *)` and returns
`EINVAL` otherwise. `valloc` and `pvalloc` align to the page size, and
`pvalloc` rounds the size up to whole pages.

An aligned request can use more memory than it asks for. For alignments up
to 64 KiB, the size is rounded up to a multiple of the alignment. A heap
smaller than 1 GiB is aligned only to the largest power of two that fits in
its size, and no allocation in it can be aligned further.

## Fork

The process heap has a fork handler. In the child, only the thread that
called `fork` exists. The handler takes back the memory that the other
threads held, so that the child can reuse it. Only the slots those threads
had cached and the large allocation each had kept for reuse stay allocated
in the child.

Heaps made by `heap_create` have no fork handler. In the child, the memory
that other threads held in such a heap stays in use.

## Limits

- nalloc runs on 64-bit Linux and needs lock-free 64-bit atomics.
- A heap's size is fixed when the heap is made, between 1 MiB and 128 TiB.
- A single allocation is at most 1 TiB. This matters only in larger heaps.
- Alignment is at most 1 GiB, and at most the heap's size.
- `heap_destroy` does not check for live allocations.
- Every span takes at least 64 KiB of address space. A process with many
  threads and size classes in use reserves more address space than it
  touches.
- Each thread registered with a heap takes one of at most 65,536 per-thread
  areas, each about 38 MiB of address space. An allocation fails in a thread
  that finds no free area. A process whose address space is limited, for
  example with `ulimit -v`, to less than 64 areas cannot allocate at all.
- Only the process heap is repaired after `fork`.

[Design](design.md#limits) lists the limits of the internal structure.
