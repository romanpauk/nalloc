# Design

nalloc is a small C17 allocator for Linux. The aims, in order: minimal code, speed
above jemalloc, tcmalloc and mimalloc, and comparable resident memory. The source,
in `src/`, is one file per part, each function named after its file: `heap.c`
(spans, threads and the allocation paths), `pool.c` (a heap's blocks, taken,
given back and purged), `region.c` (a heap's reservation), `stack.c` (the
threads' rows of recycled slots), `class.h` (size classes), `internal.h` (the types
shared by them), `heap.h` (the API) and `preload.c` (the malloc ABI).

## Structure

A **heap** is one reservation of address space, `MAP_NORESERVE`, in two parts. The
first sixteenth, at least 64 MiB and at most 4 GiB, and the metadata stay on small
pages (`MADV_NOHUGEPAGE`); the rest asks for huge pages (`MADV_HUGEPAGE`), unless
fewer than four would fit. Huge pages save page faults and TLB misses where memory
is used densely, and cost where it is not: the first touch of a 2-MiB range
commits all of it, and the kernel's collector refills a partly returned huge page.
So a thread's first span of each class stays on small pages: many threads with
little data each have only those, barely written. What has shown itself dense
takes the huge part, the spans of a class that needs more than one and large
runs, once the heap has used 8 MiB: in a smaller process, one mostly empty huge
page would be much of its memory. A span of half a huge page or more, the
classes of slots from 64 KiB, stays on small pages: its slots are freed one at a
time, and a huge page would keep every one of them resident while any is used.
Either part lends to the
other when full. From the huge part, free blocks go back only as whole huge pages
(32 blocks all free for the delay), so the collector has nothing to refill; the
free blocks of a partly used one stay resident for reuse. A
heap given a size (`heap_create(size)`, or `NALLOC_HEAP_SIZE` for the process
heap) reserves exactly that, from 1 MiB to 128 TiB rounded up to a block, and never
hands out more: a hard memory budget. Without one it reserves 256 GiB (process
heap) or 16 GiB, halving down to 1 GiB if the map fails. The base is aligned to
the largest power of two up to 1 GiB that fits in the size. Nothing is committed or
touched until used. The region is cut into 64-KiB **blocks**. Eight arrays sit
beside it, all untouched until a block is used:

- `route[block]` points to the span that owns the block; releasing a span clears
  only its first block's entry, the one fork recovery reads, since nothing reads
  the entry of a free block;
- `tag[block]` is the address of the owning thread's record plus the span's
  class, plus 64 if the span has objects of several slots (below); records are
  aligned to 128 bytes, so a free subtracts its own record's address and has, in
  one load, whether it owns the slot (the difference is below 64) and the class
  (the difference itself, or its low six bits for another thread's slot), and
  that a span with such objects takes a path of its own, which the common one
  never reads the span to know;
- `desc[block]` holds the 64-byte descriptor of a span or large run starting there;
- `ret[block]` holds 512 bytes of returned-slot bits for a small span there;
- `loc[block]` holds 512 bytes of free-slot bits for a small span there;
- `freed[block]` is when a free block was freed, in milliseconds, or 0 if it is clean;
- `bits[]` marks blocks in use;
- `grps[]` holds the groups of spans (below), numbered from 1, one for every block
  and a few thousand more, chained on a free list under a spin lock when given
  back.

A pointer finds its span with `route[(p - base) >> 16]`; pointers outside the
region are ignored, which makes `free(NULL)` and foreign pointers harmless.

A **span** is a run of blocks owned by one thread and holding slots of one size
class: sixteen slots, or one block, whichever is larger. **Classes** are strides:
16 through 128 in steps of 16, then four per power of two through 512 KiB (56
classes, at most 25% apart). Larger requests are **large runs**: whole blocks, one
route entry, freed directly.

Two span kinds share one descriptor:

- *Small* strides (under 1 KiB) keep free slots as bits in the block's `loc`
  words, with a word in the descriptor marking which of them have any (`mask`),
  and take remote frees as bits in the block's `ret` words, with a word marking
  which have any (`returned`). A slot number is the offset times a per-class
  reciprocal, not a division. A fresh span has every slot free.
- *Big* strides (1 KiB and up) have at most 64 slots per span, so the first `loc`
  and `ret` words hold them all. A big stride is a cache line longer than its class
  size, a multiple of 1 KiB: slots one stride apart then start on different cache
  sets, where equal sizes one power-of-two apart would all fall in one set, and
  walking the same offset in many equal objects in turn would evict itself.

An object of a big span may own several slots in a row, which is how it grows in
place. Bit k of the span's extent word, the fifth of its block's `loc` words, which
a big span has no other use for, is set for each slot that continues the object
before it; an object's slots are its own and the continuations after it, and its
usable size their strides. `realloc` claims the slots after an object when they are
free, in the word or in the cell of the span's owner, which only the owner may do,
sets their extent bits and, the first time in a span, adds 64 to the tags of its
blocks, so that frees in it take the slow path: a free there gives back all of an
object's slots, to the word or the cell if the thread owns the span and posted to
the owner if not, and never puts such an object on a row. An object whose next
slot is in use, or that ends its span, is copied, its slot goes back to the word
and not onto the row, where it would be the next one taken with the neighbour that
stopped it still in use, and a slot that ends the span is kept out of use until the
span is empty, the sixth word of the block: handed out again it would be the next
object's, which could not grow either, for ever. Kept slots count as in use, and a
span with nothing in use but them is empty. Whoever applies returns to a span clears
the extent bits of the slots they free.

Nothing is ever written into a freed object: no free list runs through freed
memory, so a use after free cannot corrupt the allocator and allocation never
chases a pointer into cold memory. Free slots are bits, and the levels that
hold them are the same at each step, a word of bits over children that have
something free:

- a **word** of `loc` is 64 slots of a span, a bit each;
- a span's `mask` has a bit per word with any free slot;
- a **group** is up to 64 spans of one class of one thread: `avail` has a bit per
  span with a word to take, `occ` a bit per place in use, `blk` the blocks. A
  thread's groups of a class are a chain. Groups live in the heap, so a thread
  giving back another thread's slot reaches the owner's group without the
  owner's record;
- the thread holds a **row** and a **cell** per class on top.

A thread takes and gives back whole words. Allocation takes the first word with
free slots (`ctz` on `avail`, then on the span's `mask`).

The **row** is a class's recycled slots as pointers, in the thread's slot of the
reservation, between `top` and `end` of its record. It starts at 64 slots, fewer
where they would hold more than 4 MiB, and a class below 1 KiB deepens it, to at most
262144 slots or 4 MiB of them: when a free overflows the row after an allocation
found it empty, the row doubles instead of giving slots back, so a container
filled and drained in batches comes to take every slot of a batch back in any
order before anything is looked up, and pops them again. The word below each row
is never written, so it reads NULL: an allocation pops the word below the top and
finds the row empty when that is NULL, and a free compares the top with the end,
one load each and no count. The row serves the slot just freed to the next
allocation, which no bit search does as cheaply. The first 64 words of every class's
row lie together at the start of the slot, so a thread that uses a few classes
touches a page or two for all of them; a class that deepens past 64 slots moves its
row to an area of its own, and returns to the first words when it is given back.
A class touches its row from the
bottom, so a thread pays for the depth it uses, and a row that returns to its
starting depth gives back the pages of the rest.

The **cell** is the free slots of one word held by the thread as bits, with the
word's first slot, its length and its stride's reciprocal. Allocation takes its
lowest bit; a free of a slot of its word sets one. The span counts the cell's
word as in use until the cell is given back.

**Thread slots.** Every thread's rows, and the record of a heap other than the
process heap, take a slot of one reservation outside the heaps, made once (for
65536 threads, halved while the map fails), on small pages: untouched until a
class is used and no part of any heap's budget. A bit per slot marks it in use, a
thread claims the lowest free one and clears it at exit, so threads that come and
go never map or unmap anything, and the memory touched follows the most threads
alive at once and the classes each uses. An exiting thread's record is given back
with its pages, so the next thread finds it zero, and a record is never
initialised as a whole, which would touch all of it.
The process heap's record is a `_Thread_local` variable, initialised with every
class's top just above one shared NULL word, so a thread's first allocation finds
its classes empty and registers; `malloc` and `free` compute its address once
and address every field from it; another heap finds its record through a `pthread`
key with a one-entry TLS cache.

## Operations

**Allocate**: pop the class's row; else take the lowest bit of its cell; else
refill.

**Refill**, once per exhausted row and cell: register the thread if needed, post
the remote frees it gathered (below), let one other class be tended (below), take
what other threads returned to the class, and gather. Gathering takes the first
word with free slots as the cell. If no span of the class has a word, it adopts
the abandoned spans of the class, and otherwise opens a span. A span is sixteen slots or one block, whichever is larger.

**Free**: read the block's tag; if the caller owns the span, push on the class's
row. When the row is full, a slot of the cell's word joins the cell. Otherwise it
spills: a free within reach of the last that spilled, half a row and a word of
slots, is part of a run in address order, so the cell moves to its word, taking
that word's free bits and giving the old cell back, and the row is left alone;
anything else deepens a row that ran dry since it last overflowed and can go
deeper, and otherwise gives the oldest half of the row back, each slot to its
word, and keeps the new one. Giving back
to a word the thread owns sets the bit, tells the span if the word was empty and
the group if the span was, and counts the slot out of the span; a span that
reaches zero in use marks its class in a per-thread mask. Neither takes a lock, and
a free that recycles writes nothing to a span.

**Retention.** A class marked empty is tended at the next refill of any class:
its remote returns are taken, its cell and row are given back, and all its spans
are swept, which releases the empty ones to the block pool at once, where the
blocks stay resident for reuse by any class. Otherwise every eighth refill tends the
next class in turn, sweeping eight of its spans. So a class that is idle lets its
memory go, buffers that grow through the classes by realloc reuse one class's
blocks in the next, and a class in use keeps the spans it has words in.
The pool, not the span, keeps memory for a class that comes back. A pass
leaves alone a row that is deeper than it began and whose top moved since the
last pass: a class still filling and draining batches would otherwise lose them
every round; one whose row did not move is given back, and its row returns to
its starting depth.

Big slots, from 8 KiB, give their pages back while their span lives. The span is
one word of free bits, and the block's next three words record which slots were
free at the last pass, at the one before, and which have given their pages back.
A pass over the span takes the slots free at three passes in a row, gives their
pages back with
`MADV_DONTNEED`, and notes them; a slot taken again clears its note. Nothing is
written into a free slot, so a released one comes back zero. Only spans on small
pages are trimmed: a partial release would split a huge page. Slots on a row or in
a cell are not free in the bitmap and keep their pages.

**Remote frees and exit.** A span records its owner. A free by another thread
never touches the span. The thread gathers such frees that fall in one word into a
cell of its own, and posts it when a free needs another word, at its next refill,
on flush and at exit. A post is one entry, the span's block, the word and the bits,
in the queue of the owner's group, which the owner reads with one load per group
at each refill and tend, so a batch handed from one thread to another costs the
owner one cache line it has to wait for, not three. The queue is bounded, many
writers and the owner reading, and a writer tries once: if the queue is full or
closed, or the span has no owner, or it is contended, the post goes the older way,
which spreads the contention over lines and costs no waiting: one atomic OR into
the word's `ret` bits; if that word was empty, one into the span's `returned`; if
that was empty, one into the group's `rpend`, which the owner finds with one load
per group. Until posted, the slots stay in use. A thread that has no record, one
that only frees, posts each slot the older way, since a queue entry per object
costs the owner more than the three ORs. A remote free never writes into the
freed object, so the owner does not read memory another core has written.
The queue lives in the group, in the heap, not in the owner's record, which for
the process heap is thread-local storage that is gone when the thread is: a post
reaches only memory that stays. An entry is checked when it is read: if the span
has gone to another owner meanwhile, it is posted the older way.
A foreign slot is not kept on the row: the thread would hand it out again, its
objects would come to live in spans of others, and pin them there. The span,
read before the post, may be released and opened again once the owner has the
returns, so a post reads nothing after its last OR but the group it already
has.
At exit or `heap_detach` a thread closes the queue of each of its groups after
reading it to its end, which waits for a writer that has taken a cell and not yet
filled it, and later writers find it closed; it gives back its rows and cells, releases empty
spans and abandons the rest on the list of its class; a refill whose own spans
have no word adopts the abandoned spans of the class it wants and no others,
until one has a word to take, and leaves the rest for other threads: one that
took them all would hold room it does not use while the others opened spans of
their own, and those would pile up between rounds of threads that come and go. A
thread that took the spans of classes it does not use, or adopted before it
visited its own, would hold them, and the returns posted to them, without
visiting them. Returns to an abandoned span accumulate until it is adopted or until the
next check that gives blocks back, which takes every class's list, applies the
returns, releases the spans they emptied and puts the rest back: without it a
span whose last objects other threads free after their owner has gone would hold
its blocks for as long as no thread of the class refilled. Blocks released that
way skip the delay.

**Large runs** are taken from the block pool. The last one
a thread freed (up to 8 MiB) stays with the thread for the next request of its
size, which keeps a large size allocated and freed in turn off the pool.

**Realloc.** A request that fits the slot's capacity keeps the pointer; one that
falls far below it gives back what the object does not need. A large run that
stays at least half a block full gives its tail blocks to the pool, in place.
A slot or run whose object falls below a quarter of its capacity, and by at least
1 KiB, is replaced by a slot of the new size, copying only the new size, and the
old one is freed; a shrink to more than that leaves the object where it is. An object
of a big class grows in place while the slots after it in its span are free, and
a large run when the blocks after it are free, claimed in the pool like any run, so
a buffer that keeps doubling is rarely copied. Anything else allocates, copies the
old capacity and frees, into a run when the new size is more than a block, so that
the next growth is in place; the outgrown slot is freed like any other, and the
class's tending lets its emptied spans go.

**C++.** `operator new` and `operator delete` (scalar, array and sized) are defined in the
preload library and go to the same fast paths, inlined into the entries, without
libstdc++'s wrappers, which add a call and their own checks to every pair. A `new`
that fails runs libstdc++'s own
operator, which calls the new handler and throws. Aligned and nothrow forms stay in
libstdc++ and reach `malloc` and `free`.

**Alignment.** Alignment above 16 up to 64 KiB rounds the size up to a multiple
of it and takes a fixed class: every class size at least the alignment is then a
multiple of it, and spans start on a block. Padded big strides keep only 64-byte
alignment, so a big class aligned beyond that takes a slot from a span of the
thread's whose stride is the class size, or the newest recycled slot of the
class when that one happens to be aligned. Those spans take no part in the
masks of spans with words to take. Anything else takes a large run
placed on the alignment, up to the base's own alignment (1 GiB in heaps of 1 GiB
and more).

**The block pool** is one bitmap of blocks in use, with no lock. A run is claimed
one word at a time with a compare-and-swap of its bits, and the claim is undone if
any word of it turned out to be taken; a run is given back by clearing its bits. The
search is first fit from a hint, the lowest block that may be free, which a give
lowers and a take advances: first in the part wanted, from its own hint, then
anywhere, so a run that fits nowhere else may cross the split. Abandoned spans are a lock-free stack that a thread
empties in one exchange. Each block records when it was freed. A block stays resident for 20 ms
after that, so a burst of frees followed by allocation does not fault it back in;
the first free after the delay (checked at most every 5 ms) gives every block
older than the delay back with `madvise(MADV_DONTNEED)`. That pass reads the blocks
ever used: below the split up to the highest one used there, then from the split,
so a heap whose huge part is in use does not walk the unused rest of its small part
(65536 blocks in a heap of 64 GiB or more). The mapping stays: only
the pages go, and a block reused later faults them in again, a page at a time. There
is no timer and no
background thread: an idle process keeps what it holds until its next free, except
that a thread which gives back at least eight blocks as it exits purges at once,
since threads that leave with much memory idle may be the last to free.
`heap_retain(ms)` sets the delay (`SIZE_MAX`: never) and gives back the blocks
already older than it, so `heap_retain(0)` gives everything back at once.

**Fork.** Only the calling thread exists in the child, so nothing is in flight there
and a handler reclaims what the others held: it rebuilds the block bitmap from the
spans and runs that exist, which frees the blocks that vanished threads had
claimed, and it abandons their spans so that the child adopts and reuses them. What
stays lost in the child is the rows and cells of those threads, whose slots count as in
use in their spans, their shares of the reservation for rows, which
the handler cannot tell from the caller's own in other heaps, and the run each of
them kept for reuse. Only the process heap has a handler.

What the core takes from the system is named in one place, `internal.h`: the
mappings (mmap, munmap, madvise), a clock, errno, the once, the thread key with
its exit hook, the fork hook, getenv, strtoull and strchr for the process heap,
and memset, memcpy and memmove. By default these are the C library's. A program
without one, which makes its heaps with `heap_create`, builds the core with
`NALLOC_SYSTEM` set to a header that declares them under the same names; it also
gives the core its thread-local records (TLS), and calls `heap_detach` when a
thread of its own ends if it has no key to do that. With `NALLOC_NO_PROCESS_HEAP`
defined there too, the core has no process heap: the NULL heap refuses with
ENOMEM, getenv, strtoull, strchr and the fork hook are not needed, and the thread
record of the process heap, which serves no one, has no initial image to copy into
each thread's TLS. The clock times the retention delay and nothing else, so what
the core takes of it is a count of milliseconds that never goes back, from any
origin, of which it reads the low 32 bits; by default it is the coarse monotonic
clock. A program with a clock of its own names a function that returns that count
as `NALLOC_CLOCK`. With `NALLOC_NO_CLOCK` there is no clock and no time passes: a
free block is never older than a delay but 0, so it stays until `heap_retain(0)`,
after which each free gives its blocks back, or until a thread that leaves with
eight blocks or more gives them back as it exits. That costs the least code, since
the delay's comparison stays as it is and only the count stands still.

## Limits

- The address space is fixed when the heap is made. A request that finds no free
  run first gives back the calling thread's kept run, recycled slots and empty
  spans and tries again; what other threads hold idle still counts against the
  size.
- A heap below 1 MiB is refused: each class in use takes at least one block. In
  a small heap, a class whose span would take more than an eighth of it takes
  whole-block runs instead (in a 1 MiB heap, strides above 8 KiB).
- A large run is at most 2^24 blocks (1 TiB), which matters only in larger heaps.
- `heap_destroy` refuses while threads are registered but does not count live
  allocations; destroying a heap invalidates them.
- Spans are at least 64 KiB of address space, so a process with many threads and
  classes reserves more address space than it touches.
- `calloc` of a large run zeroes only the blocks that were written since they were
  last given back or created; a run freed within the delay is written again, where
  giving its pages back would fault them in again if the program uses them.
- A large run costs four atomic read-modify-writes through the pool (claim, hint,
  give, and the search hint again), where a lock would cost two.
- The requested size is not recorded, so a growing `realloc` copies the whole capacity
  of the old slot, up to 25% more than the request. Eight classes per power of two
  would copy less but raise resident memory with many threads, because each thread
  would hold partly used spans in twice as many classes.
- A slot of a class below 1 KiB never grows in place, and an object of a big class
  grows only as far as its span goes and while the slots after it are free, in the
  word or the owner's cell and not on a row; another thread's object, one whose
  next slot is in use, and one that ends its span are copied, into a slot of the
  class of the new size or a run above 512 KiB, which then grows in place. The
  slot that ends a span, when an object at it is outgrown, stays out of use until
  the span is empty.
- A free that the row cannot hold does bit arithmetic where a free list through
  the slots would do two stores, and a free into the cell a multiplication and a
  read-modify-write: containers that fill and drain more objects of one class
  than the row holds, 262144 slots, pay for it, and the first rounds of a new
  batch size, in which the row learns its depth.
- A thread that stops allocating without exiting keeps a row and a cell per
  class, counted in use in their spans, until another class's refill tends it;
  a deep row it moved since the last pass stays for one more.
- A thread's slot in the reservation is about 38 MiB of address space, so a
  process limited to less than that times 64 cannot have its threads' rows.
- A small span that receives remote frees touches 512 bytes of `ret` words, and
  one with freed slots 512 bytes of `loc` words.

## Measuring

`nbench run` (`benchmarks/nbench_conf.py`) compares nalloc with other
allocators and writes a report under `build/reports/`; [the benchmark guide](benchmarks/README.md) describes the
cases and the method. Results are not kept in the repository: they depend on the
host, and this one drifts by up to 2x between minutes, so only runs of one session
compare. Instrumented builds are correctness checks, never performance evidence.

Choices that carry measured weight, each with what dropping it costs:

- **A row of recycled slots per thread and class.** Without it, rolling over
  objects of 512 B and up is several times slower, because frees scatter over spans
  while allocation draws from one, and an alternating allocate and free finds no
  hot slot.
- **A row that deepens.** A container of thousands of nodes freed in an order
  that is not a run otherwise pays a lookup per slot to give them back and a
  gather to take them again; the cost is the row's pointers, eight bytes a slot, in
  threads that batch.
- **Leaving a moving deep row alone.** Passes that drained it every round kept
  the depth from ever reaching a batch of thousands, whichever class the pass
  came for; the cost is that classes a thread has just finished with hold their
  slots one pass longer.
- **A free-bit word for big strides.** Chaining freed big objects instead makes
  allocation chase pointers into cold memory.
- **Releasing big slots that stay free.** A workload that keeps a few hundred
  large objects and replaces them at random holds, without it, every slot it ever
  touched in a span of five megabytes; with it, and a row budget of 4 MiB so that
  freed slots reach the bitmap instead of sitting on the row, resident memory
  falls to about that of allocators that decay pages, for a few percent of time
  on that workload. Three passes rather than two: a released slot that is taken
  again faults its pages back in the kernel, which the counters of user time do not
  show, and two passes made that the larger part of the workload's time. A row
  budget of 2 MiB or less costs more time and gains little more, and a smaller
  budget without the release gains nothing, since a slot on the bitmap is as
  resident as one on the row.
- **Small pages for spans of big slots.** A class of 320 KiB slots has spans of
  five megabytes; on huge pages each committed 2 MiB holds the slots freed in it,
  so a workload replacing a few hundred such objects keeps most of its freed slots
  resident, where on small pages only the touched slots count. A slot's first
  touch then faults page by page; no benchmark showed a difference in time.
- **Giving back by age, not at every free, and after 20 ms.** Giving back at every
  free faults in again the memory a shrinking working set is about to reuse, and
  a delay of a few milliseconds gives back blocks that random churn leaves free
  for a moment and then reuses, which multiplies faults and time. Shorter than
  20 ms also costs with many threads even without refaults: every return makes
  the kernel flush the TLBs of the process's threads. Longer holds memory for no
  measured saving, since the huge part gives back only whole huge pages, which
  churn rarely empties.
- **A lock-free block pool.** A mutex puts threads to sleep when several take large
  runs, and a spin lock burns their CPU instead.
- **The kept large run.** Without it, each large allocation and free goes through
  the pool.
- **Objects of several slots in a big span.** A `realloc` that outgrows a slot
  otherwise copies the whole old capacity at every step through the sizes from
  1 KiB to 512 KiB, which nothing in the allocator can avoid, where an object that
  takes the slots after it is not copied. Growing in run classes of the pool
  instead would give the same and would go through its atomic operations on every
  allocation and free of those sizes and every purge of its blocks.
- **Extents marked in the tag.** With the mark in the span alone, every free would
  have to read the span's descriptor before it could push a slot on the row.
- **Keeping the slot that ends a span.** An object at the last slot cannot grow; put
  back in the word, it is the lowest free slot, so the next object gets it, fails,
  and puts it back, for every object of the class from then on.
- **Giving back on a shrink only below a quarter.** A shrink that always kept the
  block pinned a slot or run of any size for an object of a few bytes, and no
  other allocator did. Moving at every shrink to half copies each of them, which
  a fault in the new slot makes cost far more than keeping the object; a quarter
  keeps waste to what the classes already allow and moves only the objects that
  waste most. A large run gives its tail back at any shrink, since that copies
  nothing.
- **Returned-slot bits for small spans.** Returning remote frees on an atomic list
  through the freed objects makes the owner's collection read memory another core
  wrote, and slows hand-offs between threads.
- **`-falign-functions=64`.** Code position alone moves the fast paths by several
  cycles with identical instructions; do not compare builds that differ in flags.
- **A cache line of padding in big strides.** Without it, many equal buffers
  appended to in turn miss the cache on nearly every write, and touching every
  page of a batch of equal big objects runs several times slower.
- **A 32-bit division for big strides' slot numbers.** A shift and a
  multiplication by the odd factor's inverse takes more instructions per
  operation. Small strides multiply by a table of reciprocals, which is exact
  within a block.
- **Whole words between levels.** Taking freed slots one call per allocation
  costs a call and the bit arithmetic on every allocation after the row runs out;
  a word as the cell serves up to 64 of them, and one with few slots is as cheap
  to serve as one with many.
- **The cell follows a run of frees.** A drain in address order otherwise fills
  and spills the row again and again; moving the cell to the word of the run gives
  each 64 frees one word.
- **Giving evicted slots back one by one.** Slots leave the row in the order they
  were freed; gathering those that share a word costs an unpredictable branch per
  slot on scattered frees and saves nothing there, and runs never reach eviction
  in bulk.
- **Remote frees gathered per word, and not kept.** Keeping another thread's
  freed slots on the row makes the objects it hands out live in others' spans, which
  keeps those spans from emptying; resident memory then grows in workloads where
  threads free each other's objects, and a thread that touches the objects it
  receives finds their memory cold, where the owner would have found it warm.
  Hand-offs between two threads are faster for it, and everything else is not.
- **A queue per group, tried once.** A queue in each thread's record puts every
  writer on one tail, which costs the cases where many threads free into one owner
  more than it saves, makes the record larger on every thread, and points writers
  into thread-local storage that may be gone. A queue in the group has the writers
  of one owner's class on it and nothing else; a writer that finds it contended or
  full does not wait, it posts the older way. Threads that only free post each
  object the older way, since an entry per object costs the owner more than three
  ORs.
- **Tending a class when a span of it empties.** Left to the rotation alone, a
  class whose spans emptied holds blocks that another class needs, and a cell
  moved onto a drained word keeps its span in use until the class is tended.

## Prior art and novelty boundary

[Mimalloc](https://github.com/microsoft/mimalloc) already uses sharded local and
remote free paths; current v3 also separates metadata and improves sharing.
[Snmalloc](https://github.com/microsoft/snmalloc) is built around returning remote
allocations to their owner. [TCMalloc's Temeraire](https://google.github.io/tcmalloc/temeraire.html)
explicitly treats huge-page packing and release as allocator policy.

Those ingredients are established. The claim here is narrower: one reservation
with arithmetic routing, per-thread recycled slots over spans with a free-bit word
for big strides, and a lock-free block pool, are enough to compete with them on
the workloads in `benchmarks/` with a small fraction of the code. Do not advertise it as a new
algorithm or as faster than those allocators outside those workloads.
