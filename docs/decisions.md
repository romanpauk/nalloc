# Decisions

This page keeps the measured comparisons behind nalloc's choices: the
alternatives that were tried, what they cost, and why they lost.
[Architecture](architecture.md) argues each choice, and an entry here adds only
the measured part that the argument there lacks. [Design](design.md) gives the
mechanisms. The sections follow the layers of the architecture.

## Measurement method

Each comparison is an A/B run of two release builds in one session, judged by
hardware counters, as [How to check it](architecture.md#how-to-check-it)
describes. `nbench run` (configured in `benchmarks/nbench_conf.py`) compares
nalloc with other allocators and writes a report to `build/reports/`.
[Benchmarks](benchmarks.md) describes the cases and the method. Results are not
kept in the repository, because they depend on the host, and the development
host drifts considerably between runs.

## Heaps

**A heap is its own reservation, not a run of the process heap.** A heap carved
from a run of the process heap would skip the mapping and could reuse pages the
process heap already has resident. It would not skip its metadata: the route
table, the descriptors, the bitmaps and the groups must start out zeroed, so
they need a fresh mapping or zeroing that grows with the heap's size, and
taking and returning a large run costs the process heap a walk of its blocks.
A plain `free` of such a heap's pointer would also land inside a live run of
the process heap and corrupt it, where a pointer outside the process heap's
reservation fails its address check. A heap reused through
`nalloc_heap_reset` keeps its mapping, metadata, registration and resident
pages, and costs a small fraction of either.

## Size classes

**A cache line of padding in big strides.** Without it, appending to many equal
buffers in turn misses the cache on nearly every write. Touching every page of a
batch of equal big objects also runs several times slower.

## Recycling and free-slot tracking

**A row of recycled slots per thread and class.** Without the row, rolling
allocation and free of objects of 512 bytes and up is several times slower,
because frees scatter over the spans while allocation draws from one of them.

**Passes skip a grown row in use.** If passes drained a grown row whose depth
has changed since the previous pass, the row would never reach the depth of a
batch of thousands, whichever class the pass ran for. The cost is that classes
a thread has just stopped using hold their slots for one more pass.

**Whole words between levels.** Taking freed slots one call per allocation
costs a call and the bit arithmetic on every allocation once the row is empty.
A word held as the cell serves up to 64 allocations, and a word with few free
slots costs as little to detach as one with many.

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

**Remote frees posted, not recycled.** A thread that kept the slots of other
threads on its own row would allocate them again, and its objects would come to
reside in other threads' spans. The resident set size then grows in workloads
where threads free each other's objects. A thread that accesses the objects it
receives also finds their cache lines cold, where the owner would have found
them warm. Recycling remote slots would speed up only one kind of workload,
hand-offs of objects between two threads. An atomic free list threaded through
the freed objects slows those hand-offs instead, because the owner reads memory
that another core wrote.

**A queue per group.** A queued post costs the owner one cache-line transfer
to wait for per batch handed from one thread to another, where a bitmap post
costs three. A queue in each thread record instead would put every producer on
one `tail`. That costs more than it saves when many threads free into one
owner, enlarges the record of every thread, and directs producers into a record
whose slot another thread may already have taken. A queue in the group is
contended only by the producers for one class of one owner. Threads that only
free make a bitmap post for every object, because a queue entry per object
costs the owner more than three fetch-ORs. The queue holds eight entries. Every
group of every thread carries the queue, so its entries are resident in each
class a thread uses; a queue of four times as many entries overflows less often
in workloads of random remote frees, and measured no faster there.

**The record in the thread slot, reached through a thread-local pointer.** A
record in thread-local storage is copied into every thread at creation, so it
commits its pages in threads that never allocate, and in a thread that
allocates it takes a page of its own beside the stack, where the record in the
slot shares a page with the lanes of the first classes. Loading the pointer
costs the fast paths the same number of instructions as computing the address
of a thread-local record.

**Per-class state in the class's lane.** The fields of a class that the fast
paths do not read are in the class's lane, next to its row, and not in the
record. In the record they would make it span a page more, which a thread that
uses one class touches as well.

## Reclaiming memory

**Windows commits pages as storage is claimed.** Committing all the process
heap's metadata at creation would consume gigabytes of commit charge before
the program allocates anything. Committing when the pool, a group or a thread
slot grows bounds that charge to storage the allocator has used and keeps
system calls out of allocation from a row or cell.

**Decommitting big slots that stay free.** Without this, a workload that keeps
a few hundred large objects and replaces them at random keeps every slot it
ever touched committed, in spans of five megabytes. With it, and with a row
limit of 4 MiB so that freed slots reach the bitmap instead of staying on the
row, the resident set size falls to about that of allocators that decay pages,
at a small CPU-time cost on that workload. A smaller row limit without
decommitting gains nothing, since a slot in the bitmap is as resident as one on
the row. A row limit of 2 MiB or less costs more time and gains little more.

The threshold is three sweeps, not two. When a decommitted slot is allocated
again, the kernel page-faults its pages back in. The user-time counters do not
show these faults, and with two sweeps they take most of the workload's time.

**Small pages for spans of big slots.** A class of 320 KiB slots has spans of
five megabytes. On huge pages, each committed 2 MiB keeps the slots freed in it
resident, so a workload that replaces a few hundred such objects keeps most of
its freed slots resident. On small pages, only touched pages are resident. A
slot's first touch then faults in page by page, but no benchmark showed a
difference in time.

**A retention delay of 20 ms.** A delay of a few milliseconds decommits blocks
that random churn leaves free briefly and then reuses, which multiplies page
faults and time. A delay below 20 ms also costs time with many threads even
without refaults, through the TLB shootdowns of the additional `madvise`
calls. A longer delay holds memory for no measured saving, since the huge-page
part decommits only whole huge pages, which churn rarely empties.

**A pass over a class when one of its spans empties.** With round-robin passes
only, a class whose spans emptied would hold blocks that another class needs. A
cell moved onto a drained word would also keep its span in use until the
class's pass.

## realloc

**Multi-slot objects in a big span.** Without them, a `realloc` that outgrows a
slot copies the whole old capacity at every step through the sizes from 1 KiB
to 512 KiB. Serving those sizes as runs from the block pool instead would also
avoid the copy, but every allocation and free of those sizes, and every purge
of their blocks, would then perform the pool's atomic operations.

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

**Small allocations fall through to the row pop.** The row pop returns the
non-null pointer it checked, so C++ `new` can return it directly. A taken
jump on a row hit increases branch misses in the hash-table fill loop on
x86-64.

**`-falign-functions=64`.** Code placement alone changes the fast paths by
several cycles with identical instructions. Builds that differ in flags are
therefore not comparable.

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
