# Design

nalloc is a small C17 allocator for Linux. The aims, in order: minimal code, speed
above jemalloc, tcmalloc and mimalloc, and comparable resident memory. The source
is `src/heap.c` (the allocator), `src/heap.h` (its API) and `src/preload.c` (the
malloc ABI): 1,008 lines.

## Structure

A **heap** is one reservation of address space, `MAP_NORESERVE`, no huge pages. A
heap given a size (`nalloc_heap_create(size)`, or `NALLOC_HEAP_SIZE` for the process
heap) reserves exactly that, from 1 MiB to 128 TiB rounded up to a block, and never
hands out more: a hard memory budget. Without one it reserves 256 GiB (process
heap) or 16 GiB, halving down to 1 GiB if the map fails. The base is aligned to
the largest power of two up to 1 GiB that fits in the size. Nothing is committed or
touched until used. The region is cut into 64-KiB **blocks**. Five arrays sit
beside it, 588 bytes per block, all untouched until a block is used:

- `route[block]` points to the span that owns the block;
- `desc[block]` holds the 64-byte descriptor of a span or large run starting there;
- `ret[block]` holds 512 bytes of returned-slot bits for a small span there;
- `freed[block]` is when a free block was freed, in milliseconds, or 0 if it is clean;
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
`nalloc_heap_detach` a thread returns its recycled slots, releases empty spans and
abandons the rest on the heap's list; any thread's slow path adopts one. Returns to
an abandoned span accumulate until it is adopted.

**Large runs** are taken from the block pool. The last one
a thread freed (up to 8 MiB) stays with the thread for the next request of its
size, which keeps rolling large sizes at a few dozen cycles.

**Realloc.** A request that fits the slot's capacity keeps the pointer. A large run grows
in place when the blocks after it are free, claimed in the pool like any run, so
doubling a buffer from 1 MiB to 256 MiB copies nothing (43 ms against tcmalloc's 180,
jemalloc's 867, mimalloc's 893 and glibc's 45 in a loop of six such doublings). Anything
else allocates, copies the old capacity and frees.

**C++.** `operator new` and `operator delete` (scalar, array and sized) are defined in the
preload library and go to the same fast paths, inlined into the entries, without libstdc++'s
wrappers, which cost about 30 instructions and a call per new/delete pair (a `list`
rolling over 1,024 elements takes 4.1 ns per element with them replaced, 5.3 ns without). A `new` that fails runs libstdc++'s own
operator, which calls the new handler and throws. Aligned and nothrow forms stay in
libstdc++ and reach `malloc` and `free`.

**Alignment.** Alignment above 16 up to 64 KiB rounds the size up to a multiple
of it and takes a fixed class: every class stride at least the alignment is then a
multiple of it, and spans start on a block. Anything else takes a large run
placed on the alignment, up to the base's own alignment (1 GiB in heaps of 1 GiB
and more).

**The block pool** is one bitmap of blocks in use, with no lock. A run is claimed
one word at a time with a compare-and-swap of its bits, and the claim is undone if
any word of it turned out to be taken; a run is given back by clearing its bits. The
search is first fit from a hint, the lowest block that may be free, which a give
lowers and a take advances. Abandoned spans are a lock-free stack that a thread
empties in one exchange. Each block records when it was freed. A block stays resident for 100 ms
after that, so a burst of frees followed by allocation does not fault it back in;
the first free after the delay (checked at most every 25 ms) gives every block
older than the delay back with `madvise(MADV_DONTNEED)`. The mapping stays: only
the pages go, and a block reused later faults them in again (about 1.1 µs per 4 KiB
page here, against 0.1 µs when resident). There is no timer and no
background thread: an idle process keeps what it holds until its next free.
`nalloc_heap_retain(ms)` sets the delay (`SIZE_MAX`: never) and gives back the blocks
already older than it, so `nalloc_heap_retain(0)` gives everything back at once.

**Fork.** Only the calling thread exists in the child, so nothing is in flight there
and a handler reclaims what the others held: it rebuilds the block bitmap from the
spans and runs that exist plus the caller's block of recycled slots, which frees the
blocks that vanished threads had claimed and their blocks of recycled slots, and it
abandons their spans so that the child adopts and reuses them. What stays lost in the
child is the recycled slots of those threads, which count as in use in their spans,
and the run each of them kept for reuse. Only the process heap has a handler.

## Limits

- The address space is fixed when the heap is made. A request that finds no free
  run first gives back the calling thread's kept run, recycled slots and empty
  spans and tries again; what other threads hold idle still counts against the
  size.
- A heap below 1 MiB is refused: each thread takes one 64-KiB block of every heap it
  uses for its recycled slots, and each class in use takes at least one block. In
  a small heap, a class whose span would take more than an eighth of it takes
  whole-block runs instead (in a 1 MiB heap, strides above 8 KiB).
- A large run is at most 2^24 blocks (1 TiB), which matters only in larger heaps.
- `nalloc_heap_destroy` refuses while threads are registered but does not count live
  allocations; destroying a heap invalidates them.
- Spans are at least 64 KiB of address space, so a process with many threads and
  classes reserves more address space than it touches.
- `calloc` of a large run zeroes only the blocks that were written since they were
  last given back or created; a run freed within the delay is written again, where
  giving its pages back would fault them in again if the program uses them.
- A large run costs four atomic read-modify-writes through the pool (claim, hint,
  give, and the search hint again), where a lock cost two: batches of 64 runs of
  1 MB and 4 MB take 97 and 169 cycles per pair.
- The requested size is not recorded, so a growing `realloc` copies the whole capacity
  of the old slot. With four classes per power of two that is up to 25% more than the
  request; eight per power of two cut a 2,177 to 4,355 byte resize by 9% and a 65,537
  to 131,075 byte one by 10%, but raised resident memory at eight threads in the
  pressure probe by half (7.5 against 5.0), because each thread's spans are shared by
  twice as many classes.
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
| 1,000,000 | 97 / 28 | 1,067 / 822 | 261 / 233 | 545 / 720 |
| 4,000,000 | 169 / 21 | 1,317 / 824 | 257 / 258 | 861 / 1,299 |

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
  (2.5 s, 2.9; 2.6 s, 3.0); four threads 1.1 s, 4.6 (1.8 s, 5.0; 1.3 s, 6.1); eight
  threads 0.8 s, 5.3 (1.8 s, 6.3; 1.0 s, 6.8); sixteen threads 0.7 s, 6.7 (mimalloc
  1.0 s, 8.8). CPU time at sixteen threads is 11 s (mimalloc 14 s). After everything
  is freed and 300 ms have passed, one more free brings RSS to a few MB (one thread)
  or 200 MB (four); tcmalloc and mimalloc keep 840 to 1,270 MB.
- `calloc` of 64 MiB with one byte then written: 0 MB resident (jemalloc 0,
  tcmalloc 64, mimalloc 66), where zeroing it would touch all 64.
- Standard containers (`benchmarks/containers.cc`, ns per element, one thread unless
  noted), nalloc against jemalloc, tcmalloc, mimalloc and glibc: `list` filled and
  drained (131,072 elements) 5.9 (14.4; 10.7; 6.8; 18.4), `unordered_set` 31.2 (40.4;
  36.1; 30.8; 54.2), `set` 163 (172; 169; 163; 197), `unordered_map` of strings 44
  (57; 60; 41; 125), `list` rolling 4.1 (6.7; 5.7; 3.8; 6.7). It leads jemalloc,
  tcmalloc and glibc in all but memory-bound `set` cases and is level with or up to
  15% behind mimalloc.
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
- **A lock-free block pool.** 1.6% of the pressure probe's allocations are large
  runs and each takes the pool twice. A futex-based mutex put about 100,000 threads
  to sleep with four threads (2.0 s); a spin lock fixed that (1.1 s) but burned
  33 s of CPU at sixteen threads (2.2 s); claiming blocks with compare-and-swap
  takes 0.7 s and 10 s of CPU at sixteen threads.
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
for big strides, and a lock-free block pool, are enough to match them on the measured
workloads with a small fraction of the code. Do not advertise it as a new
algorithm or as faster than those allocators outside those workloads.
