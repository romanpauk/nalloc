# Design

A small C allocator for Linux that wins useful workloads on time, resident memory
and code size together. The source is `src/heap.c` (the allocator), `src/heap.h`
(its API) and `src/preload.c` (the malloc ABI): 844 lines. Neither universal
superiority nor research novelty is claimed; see the prior art below.

## Structure

A **heap** is one reservation of address space: 256 GiB for the process heap and
16 GiB for each `na_heap_create` heap, `MAP_NORESERVE`, no huge pages, aligned to
1 GiB. If the map fails the size halves down to 1 GiB. Nothing is committed or
touched until used. The region is cut into 64-KiB **blocks**. Three arrays sit
beside it, 584 bytes per block, all untouched until a block is used:

- `route[block]` points to the span that owns the block;
- `desc[block]` holds the 64-byte descriptor of a span or large run starting there;
- `ret[block]` holds 512 bytes of returned-slot bits for a small span there;
- `bits[]` marks blocks in use.

A pointer finds its span with `route[(p - base) >> 16]`; pointers outside the
region are ignored, which makes `free(NULL)` and foreign pointers harmless.

A **span** is a run of blocks owned by one thread and holding slots of one size
class: sixteen slots, or one block, whichever is larger. **Classes** are strides:
16 through 128 in steps of 16, then four per power of two through 512 KiB (56
classes, at most 25% apart). Larger requests are **large runs**: whole blocks, one
route entry, freed directly.

Two span kinds share one descriptor:

- *Small* strides (under 1 KiB) carve slots lazily with a bump pointer, chain
  locally freed slots in a list through the slots, and take remote frees as bits
  in the span's `ret` words.
- *Big* strides (1 KiB and up) have at most 64 slots per span, so a word of free
  bits and a word of returned bits replace the list too. Nothing is written into a
  freed big object and allocation never chases a pointer into cold memory.

A **thread record** holds, per class, the current span (and a ring of the thread's
other spans of the class), a count of recycled slots, and the recycled slots
themselves: up to 64 per class through 2 KiB strides, `65536 / stride` above, and
at least one. They live in a block of the heap of their own, which stays untouched
until a class returns a slot; a thread that uses ten classes touches about 70 KiB.
The process heap's record is a `__thread` variable, so `malloc` and `free` compile
with both addresses constant; another heap finds its record through a `pthread`
key with a one-entry TLS cache, and keeps it inside the block of recycled slots.

## Operations

**Allocate**: pop the class's recycled slot; else take from the current span;
else the slow path. **Free**: find the span; if the caller owns it, push on the
class's stack, or, when the stack is full, give the slot to the span; if not, post
to the span. Neither touches a lock or shared state, and a free that recycles
writes nothing to the span.

**Slow path**, once per span event (a full current span): register the thread if
needed, advance the thread's tick, adopt one abandoned span if any exist, halve the
recycled slots of one other class (rotating), visit up to four of its spans, then
visit up to eight spans of the wanted class to collect posted returns and take the
first with room, or open a new one. Visiting releases empty spans that have been
observed empty for 64 ticks, so alternating size phases keep their spans while an
idle class lets go of its memory.

**Remote frees and exit.** A span records its owner. A free by another thread posts
to the span (one atomic OR of the slot's bit) and never touches it again; the owner
collects on its next visit, threads the returned slots into its free list or mask
and counts them. A remote free never writes into the freed object: an earlier
version pushed it on an atomic list, and the owner's walk of that list through
memory another core had written cost 7% in a 176-byte hand-off. At exit or
`na_heap_detach` a thread returns its recycled slots, releases empty spans and abandons the rest on the
heap's list; any thread's slow path adopts one. Returns to an abandoned span
accumulate until it is adopted.

**Large runs** are taken from the block bitmap under the heap's lock. The last one
a thread freed (up to 8 MiB) stays with the thread for the next request of its
size, which makes rolling large sizes cost a few dozen cycles instead of hundreds.

**Alignment.** Alignment above 16 up to 64 KiB rounds the size up to a multiple
of it and takes a fixed class: every class stride at least the alignment is then a
multiple of it, and spans start on a block. Anything else takes a large run
placed on the alignment, up to 1 GiB (the region's own alignment).

**The block pool** is one bitmap with a first-fit search from the lowest free
block, a word at a time, under one lock per heap. The lock is taken only when a
span opens or closes, a thread registers or exits, or a large run is taken or
freed. Freed blocks stay resident up to 64 MiB; beyond that they are
`madvise(MADV_DONTNEED)`d, at most once a second, so a burst of frees does not
fault them straight back in. `na_heap_retain(bytes)` gives everything back at once
and sets the budget for later frees. An idle process keeps what it retained.

**Fork.** The process heap's lock is held across `fork` so the child never inherits
it locked. Spans of threads that do not survive stay abandoned to them.

## Limits and known costs

- The address space is fixed: 256 GiB (process heap) or 16 GiB (explicit heap),
  or whatever the fallback reaches.
- `na_heap_destroy` refuses while threads are registered but does not count live
  allocations; destroying a heap invalidates them.
- Two-thread hand-off costs about the same as the layered design at 48 B and up
  and about 12% more at 16 B (6.5 against 5.8 ns per allocate/free pair with the
  waiting excluded); four-thread mixed rolling costs about 10% more (92 against
  83 ns). Both still beat jemalloc, tcmalloc and mimalloc.
- Spans are at least 64 KiB of address space, so a process with many threads and
  classes reserves more address space than it touches.
- Fresh memory is not zeroed by `calloc`: it is written, and untouched-page
  savings for large `calloc` are not taken.

## Evidence

All results are in `measurements/2026-09-21-redesign/README.md`; performance
numbers are cycles or instructions from `perf stat` (pinned, interleaved, best of
three), because wall-clock timings on the development host drift by up to 2x
between minutes.

- 16 to 2,048 B, batch and rolling: 16.6 to 17.2 cycles per allocate/free pair,
  against 17.1 to 18.3 for the design this replaced and 18.1 to 22.8 for jemalloc.
- 4 KiB to 300 KB: 17.5 to 21 cycles, against 21 to 33 for the layered design and
  29 or more for the best of jemalloc, tcmalloc and mimalloc.
- 1 MB and 4 MB batches and rolling: 34 to 98 cycles against 233 or more for the
  best of the others.
- The public driver's 22 measured cases: fastest of the four in 17. It is slower
  than the best of jemalloc, tcmalloc and mimalloc in `rolling/16` (3.7 against
  3.4 ns), `resize/17` and `resize/2177` (9.2 against 6.9 ns; 40 against 36),
  `touched/65537/threads:1` (by 4%) and `resize/65537` (by 9%).
- Resident memory: level with the layered design and jemalloc in the rolling,
  free-90% and 100-thread probes; 70 KiB per thread for ten classes, 21 KiB for
  one.
- `-falign-functions=64` is kept: without it, moving code changed 16-byte rolling
  cost by up to 9 cycles per pair with identical instructions.

Instrumented builds are correctness checks, never performance evidence. A win must
include application-touch costs and comparable retention settings.

## What the layered design taught

The design this replaced (range engine, lock-free page provider, span descriptors,
thread ownership, size-class heap: 2,295 lines) reached the same speed by a
different route, and is documented in the studies before 2026-09-21. What it
taught, and what carried over:

- Recycling recent returns per thread and class, with the span untouched, is what
  makes rolling and batch traffic cheap; the first version of this design without
  it was three to four times slower from 512 B up.
- Big-stride spans must not chain freed objects: in batches of 64 the chase into
  cold memory cost 10 to 25 cycles per operation.
- Keeping empty spans for a while, rather than freeing them at once, is what makes
  phase changes cheap.
- Serving large runs straight from a shared page pool, without a thread's cache of
  the last run, cost 15 times more than keeping them (measured on the layered
  design); the kept run is the reason large rolling is fast.
- Code position matters: function alignment, record padding and compound-literal
  initialisation each moved cycle counts more than the changes being measured.

## Prior art and novelty boundary

[Mimalloc](https://github.com/microsoft/mimalloc) already uses sharded local and
remote free paths; current v3 also separates metadata and improves sharing.
[Snmalloc](https://github.com/microsoft/snmalloc) is built around returning remote
allocations to their owner. [TCMalloc's Temeraire](https://google.github.io/tcmalloc/temeraire.html)
explicitly treats huge-page packing and release as allocator policy.

Those ingredients are established. The claim here is narrower: one reservation
with arithmetic routing, per-thread recycled slots over spans with a free-bit word
for big strides, and one lock per heap, are enough to match them on the measured
workloads with a small fraction of the code. Do not advertise it as a new
algorithm or as faster than those allocators outside those workloads.
