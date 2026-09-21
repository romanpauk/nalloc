# Design

nalloc is a small C17 allocator for Linux. The aims, in order: minimal code, speed
above jemalloc, tcmalloc and mimalloc, and comparable resident memory. The source
is `src/heap.c` (the allocator), `src/heap.h` (its API) and `src/preload.c` (the
malloc ABI): 896 lines.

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
The process heap's record is a `_Thread_local` variable, so `malloc` and `free` compile
with both addresses constant; another heap finds its record through a `pthread`
key with a one-entry TLS cache, and keeps it inside the block of recycled slots.

## Operations

**Allocate**: pop the class's recycled slot; else take from the current span;
else the slow path. **Free**: find the span; if the caller owns it, push on the
class's stack, or, when the stack is full, give the slot to the span; if not, post
to the span. Neither takes a lock, and a free that recycles writes nothing to the span.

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
and counts them. A remote free never writes into the freed object, so the owner's
collection does not read memory another core has written. At exit or
`na_heap_detach` a thread returns its recycled slots, releases empty spans and
abandons the rest on the heap's list; any thread's slow path adopts one. Returns to
an abandoned span accumulate until it is adopted.

**Large runs** are taken from the block bitmap under the heap's lock. The last one
a thread freed (up to 8 MiB) stays with the thread for the next request of its
size, which keeps rolling large sizes at a few dozen cycles.

**Alignment.** Alignment above 16 up to 64 KiB rounds the size up to a multiple
of it and takes a fixed class: every class stride at least the alignment is then a
multiple of it, and spans start on a block. Anything else takes a large run
placed on the alignment, up to 1 GiB (the region's own alignment).

**The block pool** is one bitmap with a first-fit search from the lowest free
block, a word at a time, under one spin lock per heap. The lock is taken only when a
span opens or closes, a thread registers or exits, or a large run is taken or
freed. It is a spin lock that yields after 256 spins: holders run for about a
microsecond, and sleeping in the kernel costs far more than that. Each block records when it was freed. A block stays resident for 100 ms
after that, so a burst of frees followed by allocation does not fault it back in;
the first free after the delay (checked at most every 25 ms) gives every block
older than the delay back with `madvise(MADV_DONTNEED)`. The mapping stays: only
the pages go, and a block reused later faults them in again (about 1.1 µs per 4 KiB
page here, against 0.1 µs when resident). There is no timer and no
background thread: an idle process keeps what it holds until its next free.
`na_heap_retain(ms)` sets the delay (`SIZE_MAX`: never) and gives back the blocks
already older than it, so `na_heap_retain(0)` gives everything back at once.

**Fork.** The process heap's lock is held across `fork` so the child never inherits
it locked. Spans of threads that do not survive stay abandoned to them.

## Limits

- The address space is fixed: 256 GiB (process heap) or 16 GiB (explicit heap), or
  whatever the fallback reaches.
- `na_heap_destroy` refuses while threads are registered but does not count live
  allocations; destroying a heap invalidates them.
- Spans are at least 64 KiB of address space, so a process with many threads and
  classes reserves more address space than it touches.
- `calloc` of a large run zeroes only the blocks that were written since they were
  last given back or created; a run freed within the delay is written again, where
  giving its pages back would fault them in again if the program uses them.
- A remote free of a small object costs a 32-bit division, and a small span that
  receives remote frees touches 512 bytes of `ret` words.

## Measurements

Cycles and instructions come from `perf stat` on pinned, interleaved runs, best of
three; wall-clock timings on the development host drift by up to 2x between
minutes, so libraries are compared only within one interleaved session. Cycles per
allocate/free pair (batch of 64 / rolling over 256 live objects):

| size | nalloc | jemalloc | tcmalloc | mimalloc |
| ---: | ---: | ---: | ---: | ---: |
| 16 | 16.6 / 16.3 | 18.1 / 18.7 | 29.3 / 25.3 | 22.0 / 25.9 |
| 2,048 | 17.2 / 16.7 | 20.2 / 22.8 | 35.0 / 27.2 | 40.4 / 65.4 |
| 8,192 | 20.8 / 17.5 | 95.1 / 38.5 | 46.4 / 29.4 | 89.5 / 57.1 |
| 65,537 | 21.4 / 17.6 | 336 / 205 | 85 / 71 | 424 / 577 |
| 1,000,000 | 84 / 43 | 1,067 / 822 | 261 / 233 | 545 / 720 |
| 4,000,000 | 92 / 39 | 1,317 / 824 | 257 / 258 | 861 / 1,299 |

- The public driver (`benchmarks/malloc.cc`, 22 configurations): fastest of the four
  in 17. It trails the best of the others in `rolling/16` (3.7 against 3.4 ns),
  `resize/17` and `resize/2177` (9.2 against 6.9 ns; 40 against 36),
  `touched/65537/threads:1` (by 4%) and `resize/65537` (by 9%).
- Resident memory: right after freeing 90% of 1.2 GB, 1,195 MB (tcmalloc 1,193,
  jemalloc 861, mimalloc 1,400), since freed blocks stay for the delay; 64 runs of
  8 MiB touched, 62 freed, then 300 ms later one more free: 33 MB above the start
  (jemalloc 16, tcmalloc 512, mimalloc 554). The 125 MB probe 131 MB (jemalloc
  132); 100 threads using ten classes each, 70 KiB per thread (jemalloc 188,
  tcmalloc 29, mimalloc 720).
- A working set that shrinks: 128 runs of 8 MiB touched and freed, then 8 of them
  allocated, touched and freed every millisecond. RSS above the start falls from
  1,025 MB to 65 MB by 120 ms and the loop takes 2 faults; jemalloc holds 0 MB and
  takes 262,273 faults, because it gives back the runs it is about to reuse.
- Allocation pressure (`experiments/pressure.c`: 20 million allocations of 16 B to
  16 MiB, a live set rising from 32 MB to 512 MB and falling back, random lifetimes,
  one free in twenty crossing threads; every page touched). Wall time and mean
  resident/live ratio, nalloc against tcmalloc and mimalloc: one thread 2.0 s, 2.2
  (2.5 s, 2.9; 2.6 s, 3.0); four threads 1.1 s, 4.4 (1.8 s, 5.0; 1.3 s, 6.1); eight
  threads 1.2 s, 5.1 (1.8 s, 6.3; 1.1 s, 6.5). The eight-thread run uses 9.8 s of CPU
  (tcmalloc 10.8, mimalloc 8.6), spinning included. After everything is freed and
  300 ms have passed, one more free brings RSS to a few MB (one thread) or 200 MB
  (four); tcmalloc and mimalloc keep 840 to 1,270 MB.
- `calloc` of 64 MiB with one byte then written: 0 MB resident (jemalloc 0,
  tcmalloc 64, mimalloc 66), where zeroing it would touch all 64.
- Four threads on the mixed-size rolling case: 92 ns per pair (jemalloc 107,
  mimalloc 193, tcmalloc 350).

Choices that carry measured weight, each with what dropping it costs:

- **Recycled slots per thread and class.** Without them, rolling from 512 B up is
  three to four times slower, because frees scatter over spans while allocation
  draws from one.
- **A free-bit word for big strides.** Chaining freed big objects instead makes
  batches of 64 cost 10 to 25 cycles more per operation, from the pointer chase into
  cold memory.
- **Giving back by age, not at every free, and after 100 ms, not 10.** Giving back
  at every free takes 229,379 faults against 2 in the shrinking-set probe. With a
  delay of 10 ms, the pressure probe on one thread takes 11.6 million faults and
  16 s of wall time against 0.4 million and 2.2 s at 100 ms, for a resident/live
  ratio of 1.6 against 2.2: blocks that random churn leaves free for more than
  10 ms are given back and then reused.
- **A spin lock for the block pool.** A futex-based mutex put about 100,000
  threads to sleep in the four-thread pressure probe, almost all of them behind the
  1.6% of allocations that are large runs: 2.0 s of wall time and 2.1 s of system
  time against 1.1 s and 0.4 s.
- **The kept large run.** Without it, rolling 1 MB costs about 640 cycles per pair
  instead of 40.
- **Returned-slot bits for small spans.** Returning remote frees on an atomic list
  through the freed objects makes the owner's collection read memory another core
  wrote, and makes a 176-byte hand-off 7% slower.
- **`-falign-functions=64`.** Code position alone moves 16-byte rolling by up to 9
  cycles per pair with identical instructions; do not compare builds that differ in
  flags.
- **A 32-bit division for slot numbers.** A shift and a multiplication by the odd
  factor's inverse costs 5 to 7 more instructions per operation in batches.

Instrumented builds are correctness checks, never performance evidence. A win must
include application-touch costs and comparable retention settings.

## Prior art and novelty boundary

[Mimalloc](https://github.com/microsoft/mimalloc) already uses sharded local and
remote free paths; current v3 also separates metadata and improves sharing.
[Snmalloc](https://github.com/microsoft/snmalloc) is built around returning remote
allocations to their owner. [TCMalloc's Temeraire](https://google.github.io/tcmalloc/temeraire.html)
explicitly treats huge-page packing and release as allocator policy.

Those ingredients are established. The claim here is narrower: one reservation
with arithmetic routing, per-thread recycled slots over spans with a free-bit word
for big strides, and one spin lock per heap, are enough to match them on the measured
workloads with a small fraction of the code. Do not advertise it as a new
algorithm or as faster than those allocators outside those workloads.
