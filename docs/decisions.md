# Decisions

This page explains why nalloc works the way [Design](design.md) describes. Each
entry is a choice that carries measured weight. It states the choice and what
dropping it would cost.

## How choices are measured

`nbench run` (configured in `benchmarks/nbench_conf.py`) compares nalloc with
other allocators and writes a report under `build/reports/`.
[Benchmarks](benchmarks.md) describes the cases and the method.

Results are not kept in the repository, because they depend on the host. The
kind of host nalloc is developed on drifts a lot between runs, so only runs from
the same session can be compared. Instrumented builds, such as the sanitizer
builds, check correctness and are never evidence of performance.

## Recycling and free slots

See [Free slots](design.md#free-slots) for the structures involved.

**A row of recycled slots per thread and class.** Each thread keeps the slots it
freed on a row and hands them out again. Without the row, rolling over objects
of 512 bytes and up is several times slower. Frees then scatter over the spans
while allocation draws from one of them, and an alternating allocate and free
finds no hot slot.

**A row that deepens.** The row of a class below 1 KiB grows while the class is
used in batches. Without it, a container of thousands of nodes freed in an order
that is not a run pays a lookup per slot to give the slots back, and a gather to
take them again. The cost is the row's pointers, eight bytes per slot, in
threads that work in batches.

**Leaving a moving deep row alone.** A pass over a class does not give back a
deep row whose top has moved since the last pass. If passes drained such a row
every round, the row would never get deep enough for a batch of thousands,
whichever class the pass came for. The cost is that classes a thread has just
finished with hold their slots for one pass longer.

**A free-bit word for big strides.** Big spans keep their free slots as bits,
like small spans. Chaining freed big objects in a list instead makes allocation
follow pointers into cold memory.

**Whole words between levels.** A thread takes and gives back a whole word of
free slots at a time. Taking freed slots one call per allocation costs a call
and the bit arithmetic on every allocation after the row runs out. A word held
as the cell serves up to 64 allocations, and a word with few free slots is as
cheap to serve as one with many.

**The cell follows a run of frees.** When frees that overflow the row come in
address order, the cell moves to their word. Without this, a container drained
in address order fills and spills the row again and again. Moving the cell gives
each 64 frees one word.

**Giving evicted slots back one by one.** Slots leave the row in the order they
were freed, and each goes back to its word on its own. Gathering the slots that
share a word costs an unpredictable branch per slot when frees are scattered,
and saves nothing there. Runs of frees never reach eviction in bulk, because the
cell takes them.

## Threads and remote frees

See [Remote frees](design.md#remote-frees) for how a post works.

**Returned-slot bits for small spans.** Other threads give slots back as bits in
the `ret` words. Returning remote frees on an atomic list through the freed
objects makes the owner read memory that another core wrote, and slows hand-offs
between threads.

**Remote frees gathered per word, and not kept.** A thread gathers the slots of
other threads that it frees in one word and posts them to the owner. It does not
keep them on its own row. If it kept them, it would hand them out again, and its
objects would come to live in other threads' spans, which keeps those spans from
emptying. Resident memory then grows in workloads where threads free each
other's objects. A thread that touches the objects it receives also finds their
memory cold, where the owner would have found it warm. Keeping the slots would
make only one kind of workload faster, hand-offs of objects between two threads.
No other workload gains from it.

**A queue per group, tried once.** A writer posts to a queue in the owner's
group and does not wait for it. A queue in each thread's record instead would
put every writer on one tail. That costs more than it saves when many threads
free into one owner, makes the record larger on every thread, and points writers
into thread-local storage that may be gone. A queue in the group has on it only
the writers to one class of one owner. A writer that finds the queue contended
or full does not wait, and makes a bit post instead. Threads that only free make
a bit post for every object, because a queue entry per object costs the owner
more than three ORs.

## Returning memory

See [Returning memory](design.md#returning-memory) for the mechanisms.

**Releasing big slots that stay free.** Spans of slots from 8 KiB give back the
pages of slots that stayed free for three sweeps. Without this, a workload that
keeps a few hundred large objects and replaces them at random holds every slot
it ever touched, in spans of five megabytes. With it, and with a row budget of
4 MiB so that freed slots reach the bitmap instead of sitting on the row,
resident memory falls to about that of allocators that decay pages, at a small
cost in time on that workload. A smaller row budget without the release gains
nothing, since a slot in the bitmap is as resident as one on the row. A row
budget of 2 MiB or less costs more time and gains little more.

Three sweeps are used rather than two. When a released slot is taken again, the
kernel faults its pages back in. The counters of user time do not show this, and
with two sweeps these faults take the larger part of the workload's time.

**Small pages for spans of big slots.** Spans of half a huge page or more stay
on small pages. A class of 320 KiB slots has spans of five megabytes. On huge
pages, each committed 2 MiB keeps the slots freed in it resident, so a workload
that replaces a few hundred such objects keeps most of its freed slots resident.
On small pages, only the touched slots count. A slot's first touch then faults
page by page, but no benchmark showed a difference in time.

**Giving back by age, not at every free, and after 20 ms.** Free blocks go back
to the system once they have been free for 20 ms. Giving back at every free
faults in again the memory that a shrinking working set is about to reuse. A
delay of a few milliseconds gives back blocks that random churn leaves free for
a moment and then reuses, which multiplies faults and time. A delay shorter than
20 ms also costs with many threads even without refaults, because every return
makes the kernel flush the TLBs of all the process's threads. A longer delay
holds memory for no measured saving, since the huge part gives back only whole
huge pages, which churn rarely empties.

**Passing over a class when a span of it empties.** A span that empties marks
its class for a pass at the next refill. If passes came only in rotation, a
class whose spans emptied would hold blocks that another class needs. A cell
moved onto a drained word would also keep its span in use until the class had
its pass.

## The block pool and large runs

**A lock-free block pool.** The pool claims runs with compare-and-swap on its
bitmap. With a mutex, threads that take large runs at the same time go to sleep.
With a spin lock, they burn CPU instead.

**The kept large run.** Each thread keeps one freed large run for its next
request of the same number of blocks. Without it, each large allocation and free
goes through the pool.

## realloc

See [the design](design.md#realloc-and-objects-of-several-slots) for the
mechanism.

**Objects of several slots in a big span.** An object in a big span can grow
into the free slots after it. Otherwise, a `realloc` that outgrows a slot copies
the whole old capacity at every step through the sizes from 1 KiB to 512 KiB,
and nothing in the allocator can avoid that. An object that takes the slots
after it is not copied. Serving those sizes as runs from the block pool instead
would give the same result, but every allocation and free of those sizes, and
every purge of their blocks, would then go through the pool's atomic operations.

**Extents marked in the tag.** A span with objects of several slots adds 64 to
the tags of its blocks. If the mark were only in the span, every free would have
to read the span's descriptor before it could push a slot onto the row.

**Keeping the slot that ends a span.** An object whose new size would reach past
the end of its span cannot grow there. If its slot went back to the free word,
it would be the lowest free slot. The next object would get it, fail to grow,
and put it back, and so would every object of the class from then on.

**Giving back on a shrink only below a quarter.** A shrink moves an object only
when it falls below a quarter of its capacity. If a shrink always kept the
object in place, a slot or run of any size would stay pinned for an object of a
few bytes, which none of the compared allocators does. Moving every object that
shrinks to half its capacity would copy each of them, and a fault in the new
slot makes that cost far more than keeping the object. A quarter keeps waste to
what the classes already allow, and moves only the objects that waste the most.
A large run that stays above half a block gives its tail back at any shrink,
since that copies nothing.

## Layout and code generation

**`-falign-functions=64`.** Code position alone moves the fast paths by several
cycles with identical instructions. Do not compare builds that differ in flags.

**A cache line of padding in big strides.** Without it, many equal buffers
appended to in turn miss the cache on nearly every write. Touching every page of
a batch of equal big objects also runs several times slower.

## Prior art

[mimalloc](https://github.com/microsoft/mimalloc) already uses sharded local and
remote free paths. Its current version, v3, also separates metadata and improves
sharing. [snmalloc](https://github.com/microsoft/snmalloc) is built around
returning remote allocations to their owner. [TCMalloc's
Temeraire](https://google.github.io/tcmalloc/temeraire.html) treats the packing
and release of huge pages explicitly as allocator policy.

These ingredients are established. The claim of nalloc is narrower. One
reservation with arithmetic routing, per-thread recycled slots over spans with a
free-bit word for big strides, and a lock-free block pool are enough to compete
with those allocators on the workloads in `benchmarks/`, with a small fraction
of the code.
