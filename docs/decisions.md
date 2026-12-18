# Decisions

This page gives the reasons for the structure that [Design](design.md)
describes. Each entry is a choice that carries measured weight. It states the
choice and the cost of dropping it.

## Measurement method

`nbench run` (configured in `benchmarks/nbench_conf.py`) compares nalloc with
other allocators and writes a report to `build/reports/`.
[Benchmarks](benchmarks.md) describes the cases and the method.

Results are not kept in the repository, because they depend on the host. The
development host drifts considerably between runs, so only runs from the same
session are comparable. Instrumented builds, such as the sanitizer builds, are
correctness checks and are never evidence of performance.

## Recycling and free-slot tracking

See [Free-slot tracking](design.md#free-slot-tracking) for the data structures.

**A row of recycled slots per thread and class.** Each thread pushes the slots
it frees onto a LIFO row and serves them again. Without the row, rolling
allocation and free of objects of 512 bytes and up is several times slower:
frees scatter over the spans while allocation draws from one of them, and
alternating allocation and free finds no cache-hot slot.

**Row growth.** The row of a class below 1 KiB grows while the class is used in
batches. Without growth, a container of thousands of nodes freed in
non-sequential order pays a bitmap update per slot to return the slots, and a
word detach to allocate them again. The cost is the row's pointers, eight bytes
per slot, in threads that work in batches.

**Passes skip a grown row in use.** A pass over a class does not drain a grown
row whose depth has changed since the previous pass. If passes drained such a
row every round, the row would never reach the depth of a batch of thousands,
whichever class the pass ran for. The cost is that classes a thread has just
stopped using hold their slots for one more pass.

**A free-slot bitmap word for big strides.** Big spans track their free slots
as bits, like small spans. A free list through the freed big objects instead
makes allocation load pointers from cold memory.

**Whole words between levels.** The owner moves free slots between the bitmaps
and its cell one `loc` word at a time. Taking freed slots one call per
allocation costs a call and the bit arithmetic on every allocation once the row
is empty. A word held as the cell serves up to 64 allocations, and a word with
few free slots costs as little to detach as one with many.

**The cell follows a sequential run of frees.** When frees that overflow the
row arrive in address order, the cell moves to their word. Without this, a
container drained in address order fills and evicts the row repeatedly. Moving
the cell sends each 64 frees to one word.

**Evicting slots individually.** Slots leave the row in the order they were
freed, and each is returned to its own `loc` word. Grouping the evicted slots
by word costs an unpredictable branch per slot when frees are scattered, and
saves nothing there. Sequential runs of frees never reach eviction in bulk,
because the cell absorbs them.

## Threads and remote frees

See [Remote frees](design.md#remote-frees) for the post mechanisms.

**Remote-free bitmaps for small spans.** Other threads return slots as bits in
the `ret` words. An atomic free list threaded through the freed objects instead
makes the owner read memory that another core wrote, and slows hand-offs of
objects between threads.

**Remote frees accumulated per word, and not recycled.** A thread accumulates
the remote frees that fall in one `loc` word and posts them to the owner. It
does not push them onto its own row. If it did, it would allocate them again,
and its objects would come to reside in other threads' spans, which prevents
those spans from emptying. The resident set size then grows in workloads where
threads free each other's objects. A thread that accesses the objects it
receives also finds their cache lines cold, where the owner would have found
them warm. Recycling remote slots would speed up only one kind of workload,
hand-offs of objects between two threads. No other workload gains from it.

**A queue per group, tried once.** A producer posts to a queue in the owner's
group and never waits on it. A queue in each thread record instead would put
every producer on one `tail`. That costs more than it saves when many threads
free into one owner, enlarges the record of every thread, and directs producers
into a record whose slot another thread may already have taken. A queue in the
group is contended only by the producers for one class of one owner. A producer
that finds the queue contended or full does not wait, and makes a bitmap post
instead. Threads that only free make a bitmap post for every object, because a
queue entry per object costs the owner more than three fetch-ORs. The queue
holds eight entries. Every group of every thread carries the queue, so its
entries are resident in each class a thread uses; a queue of four times as many
entries overflows less often in workloads of random remote frees, and measured
no faster there.

**The record in the thread slot, reached through a thread-local pointer.** The
process heap's thread record is in the thread slot, and thread-local storage
holds only a pointer to it. A record in thread-local storage is copied into
every thread at creation, so it commits its pages in threads that never
allocate, and in a thread that allocates it takes a page of its own beside the
stack where the record in the slot shares a page with the lanes of the first
classes. Loading the pointer costs the fast paths the same number of
instructions as computing the address of a thread-local record.

**Per-class state in the class's lane.** The fields of a class that the fast
paths do not read are in the class's lane, next to its row, and not in the
record. In the record they would make it span a page more, which a thread that
uses one class touches as well.

**Pages of a left slot released by the purge check.** The pages of a slot that
a thread leaves are released by the next purge check, not at thread exit. A
release at exit costs every exiting thread a `madvise` call and a TLB
shootdown, which slows workloads of short-lived threads measurably, and the
next thread takes the same slot and faults the pages in again. The check runs
at most once per quarter of the retention delay. The cost is that the slots of
exited threads stay resident until a free gives blocks back to the pool after
that interval.

## Reclaiming memory

See [Reclaiming memory](design.md#reclaiming-memory) for the mechanisms.

**Decommitting big slots that stay free.** Spans of slots from 8 KiB decommit
the pages of slots that stayed free for three sweeps. Without this, a workload
that keeps a few hundred large objects and replaces them at random keeps every
slot it ever touched committed, in spans of five megabytes. With it, and with
a row limit of 4 MiB so that freed slots reach the bitmap instead of staying on
the row, the resident set size falls to about that of allocators that decay
pages, at a small CPU-time cost on that workload. A smaller row limit without
decommitting gains nothing, since a slot in the bitmap is as resident as one on
the row. A row limit of 2 MiB or less costs more time and gains little more.

The threshold is three sweeps, not two. When a decommitted slot is allocated
again, the kernel page-faults its pages back in. The user-time counters do not
show these faults, and with two sweeps they take most of the workload's time.

**Small pages for spans of big slots.** Spans of half a huge page or more stay
on small pages. A class of 320 KiB slots has spans of five megabytes. On huge
pages, each committed 2 MiB keeps the slots freed in it resident, so a workload
that replaces a few hundred such objects keeps most of its freed slots
resident. On small pages, only touched pages are resident. A slot's
first touch then faults in page by page, but no benchmark showed a difference
in time.

**Decommitting by age after 20 ms, not on every free.** Free blocks are
decommitted once they have been free for 20 ms. Decommitting on every free
faults back in the memory that a shrinking working set is about to reuse. A
delay of a few milliseconds decommits blocks that random churn leaves free
briefly and then reuses, which multiplies page faults and time. A delay below
20 ms also costs time with many threads even without refaults, because every
`madvise(MADV_DONTNEED)` makes the kernel issue a TLB shootdown to the CPUs
that run the process's threads. A longer delay holds memory for no measured
saving, since the huge-page part decommits only whole huge pages, which churn
rarely empties.

**A pass over a class when one of its spans empties.** A span that empties sets
its class in the `emptied` mask for a pass at the next refill. With round-robin
passes only, a class whose spans emptied would hold blocks that another class
needs. A cell moved onto a drained word would also keep its span in use until
the class's pass.

## The block pool and large runs

**A lock-free block pool.** The pool claims runs with compare-and-swap on its
bitmap. With a mutex, threads that allocate large runs concurrently block in
the kernel. With a spin lock, they consume CPU instead.

**The cached large run.** Each thread caches one freed large run for its next
request of the same block count. Without it, every large allocation and free
goes through the pool.

## realloc

See [realloc](design.md#realloc-and-multi-slot-objects) for the mechanism.

**Multi-slot objects in a big span.** An object in a big span can grow into the
free slots after it. Otherwise, a `realloc` that outgrows a slot copies the
whole old capacity at every step through the sizes from 1 KiB to 512 KiB, and
no allocator mechanism can avoid the copy. An object that extends into the
following slots is not copied. Serving those sizes as runs from the block pool
instead would give the same result, but every allocation and free of those
sizes, and every purge of their blocks, would then perform the pool's atomic
operations.

**The multi-slot flag in the tag.** A span with multi-slot objects adds 64 to
the tags of its blocks. If the flag were only in the span descriptor, every
free would have to load the descriptor before it could push a slot onto the
row.

**Keeping the slot that ends a span.** An object whose new size would extend
past the end of its span cannot grow there. If its slot returned to the `loc`
word, it would be the lowest free slot. The next object would be allocated
there, fail to grow, and free it again, and so would every later object of the
class.

**Moving on a shrink only below a quarter.** A shrink moves an object only when
the new size is below a quarter of its capacity. If a shrink always kept the
object in place, a slot or run of any size would stay pinned for an object of a
few bytes, which none of the compared allocators does. Moving every object that
shrinks to half its capacity would copy each of them, and a page fault in the
new slot makes that cost far more than keeping the object. A quarter bounds the
waste to what the size classes already allow, and moves only the objects that
waste the most. A large run that stays above half a block frees its tail blocks
on any shrink, since that copies nothing.

## Layout and code generation

**`-falign-functions=64`.** Code placement alone changes the fast paths by
several cycles with identical instructions. Builds that differ in flags are
therefore not comparable.

**A cache line of padding in big strides.** Without it, appending to many equal
buffers in turn misses the cache on nearly every write. Touching every page of a
batch of equal big objects also runs several times slower.

## Prior art

[mimalloc](https://github.com/microsoft/mimalloc) already uses sharded local and
remote free paths. Its current version, v3, also separates metadata and improves
sharing. [snmalloc](https://github.com/microsoft/snmalloc) is built around
returning remote allocations to their owner. [TCMalloc's
Temeraire](https://google.github.io/tcmalloc/temeraire.html) treats the packing
and release of huge pages explicitly as allocator policy.

These techniques are established. The claim of nalloc is narrower. One
reservation with arithmetic pointer-to-span lookup, per-thread recycled slots
over spans with a free-slot bitmap word for big strides, and a lock-free block
pool are enough to compete with those allocators on the workloads in
`benchmarks/`, with a small fraction of the code.
