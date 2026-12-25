# Architecture

This page describes nalloc bottom-up, from the address-space reservation to
the allocation and free paths; each layer gives its mechanism, the rejected
alternative and the cost. [Design](design.md) is the reference for data
structures and edge cases, [Decisions](decisions.md) the measurements behind
each choice. The mechanisms are established
([Prior art](decisions.md#prior-art)).

## Fast-path constraints

`free(p)` receives only the pointer, from which the allocator derives the
object's size and owning structure. The frequent calls are an allocation of a
size the thread has recently freed and a free by the allocating thread. On
these paths nalloc executes a few loads and stores to lines that only the
calling thread writes: no lock, no atomic RMW, no load from the freed object,
no per-object header, and no search whose length depends on heap state. All
other work is on slow paths amortized over many objects.

The system calls named here are Linux's. macOS and FreeBSD reserve the same
way, take no huge-page advice, and give pages back by mapping fresh ones over
them, since their `madvise` keeps the contents
([Reservation](design.md#reservation), [The retention
delay](design.md#the-retention-delay)).
Windows reserves with `VirtualAlloc` and commits pages when the allocator
obtains blocks, metadata or thread storage. The common paths use the same
rows, cells and bitmaps.

## 1. One reservation

A heap is one `mmap` reservation with `MAP_NORESERVE`: the metadata arrays,
then the data area at `base`, committed on first touch
([Reservation](design.md#reservation)). Every object lies in the data area, so
`(p - base) >> 16` indexes the per-block metadata: one subtraction, one
unsigned comparison with the heap size, one shift, one load. The comparison
also rejects NULL and foreign pointers
([Pointer-to-span lookup](design.md#pointer-to-span-lookup)). This rejects a
per-object header and an address-to-metadata map such as a radix tree. The
address space is fixed at creation: a sized heap never grows past its size, an
unsized heap reserves a large range up front, and metadata is reserved for
every block, though an entry is untouched until its block is used.

## 2. Blocks and the block pool

The data area is an array of 64 KiB blocks; block i starts at
`base + (i << 16)`, and every metadata array is indexed by block number. The
block pool allocates runs of contiguous blocks first-fit from a hint, in
`bits`, one bit per block in use ([The block pool](design.md#the-block-pool)).
A run is claimed with a CAS on each 64-bit word it covers and freed with an
atomic AND. Concurrent searches do not wait for each other: blocks another
thread has claimed read as busy and are skipped. A mutex or spin lock would
serialize span opens and large-run allocations; a free-run list or tree would
need a lock or a more complex lock-free structure.

The pool runs only when a span is opened or released and when a large
allocation misses the thread's cached run. A span or large run occupies at
least one block, and taking and returning a run costs several atomic RMWs where
a lock would cost two ([Limits](design.md#limits)).

## 3. Size classes and spans

Classes are 16 to 128 bytes in steps of 16, then four per power of two up to
512 KiB. A span is a run of blocks holding slots of one class: the fewest whole
blocks that hold 16 slots, with as many slots as fit; slot k starts
`k * stride` bytes after the first block
([Size classes](design.md#size-classes)). Segregation by size rejects
variable-sized chunks, which need a size header and coalescing. An object's
size follows from its span's class, so a 16-byte object takes a 16-byte slot.
The class of a request is one byte-table load up to 1 KiB, a bit scan with a
few shifts and additions above. The slot index is a multiplication by the
stride's fixed-point reciprocal `inv`, not a division.

Big strides, from 1 KiB, are the class size plus one cache line. Unpadded, a
power-of-two stride starts every slot in the same cache set, and code touching
the same offset of many equal objects evicts its own lines
([Small and big strides](design.md#small-and-big-strides),
[Size classes](decisions.md#size-classes)).

Internal fragmentation is up to 25% of a slot. The requested size is not
recorded, so a growing `realloc` copies the whole capacity. Each class a thread
uses holds at least one span. Aligned requests above 64 bytes in big classes
need separate unpadded spans (`plain`, [Alignment](design.md#alignment)).

## 4. Free slots are bits

A free slot is a bit in a 64-bit `loc` word of its span; nothing is written
into a freed object ([Free-slot tracking](design.md#free-slot-tracking)). This
rejects a free list threaded through freed objects, for small and big slots
alike ([Recycling](decisions.md#recycling-and-free-slot-tracking)), so:

- no allocation loads a link from the object it returns;
- free memory can be decommitted at any time, since the zero pages left by
  `madvise(MADV_DONTNEED)` break no list;
- a write after free corrupts only the object, never allocator metadata;
- a remote free (layer 7) writes bits, and the object's lines stay where they
  are.

A free into a bitmap does bit arithmetic where a free list does two stores,
and a small span with free slots touches up to 512 bytes of `loc` words.
Finding a set bit is a search; layers 5 and 6 take it off the common path.

## 5. One owner per span, and the thread record

Every span has one owner thread. The `tag` entry of each of its blocks is the
owner's thread record address plus the class; records are 128-byte aligned, so
the class fits in the low bits ([Block metadata](design.md#block-metadata)).
Spans shared between allocating threads are rejected: they need a lock or an
atomic RMW on every allocation and free.

The thread record holds what the fast paths read: per class c, the bounds
`top[c]` and `end[c]` of the row, a LIFO stack of pointers to slots the thread
itself freed, and the cell (layer 6). Record and rows lie in the thread's
thread slot, which only that thread writes
([The thread record](design.md#the-thread-record),
[The row](design.md#the-row)). For the process heap, the record is one load of
the thread-local pointer `here`. Before registration it points at `idle`, a
shared, never-written record whose rows are empty, so the first allocation
falls into the refill, which registers the thread; no fast path tests for
initialization
([Threads and remote frees](decisions.md#threads-and-remote-frees)).

A free loads the block's tag and subtracts the caller's record address; a
difference below 64 identifies the owner and is the class, with no header,
descriptor load or thread-id comparison. Push is one comparison of `top[c]`
with `end[c]` and two stores. Pop loads the word below `top[c]` and, if it is
not NULL, stores `top[c] - 1`; the word below a row's base is never written and
reads NULL, so the row keeps no count. LIFO order returns the most recently
freed slot, the one most likely still cached. A row grows while its class is
used in batches, so a container filled and drained in any order cycles through
the row without touching a bitmap
([Recycling](decisions.md#recycling-and-free-slot-tracking)).

Each class a thread uses costs a floor: a span, a group (layer 6) and the
class's lane in the thread slot. In a small heap the spans alone can take
most of the blocks ([Limits](design.md#limits)). Slots on a row count as in
use, and an idle thread keeps them until one of its refills runs a pass over
the class (layer 10). A grown row costs eight bytes per slot it holds.

## 6. Cells, groups and the summary bitmaps

With the row empty, an allocation takes the lowest set bit of the class's
cell: one `loc` word detached from its span into the thread record, with the
word's address and stride ([The cell](design.md#the-cell)). With the cell
empty, the refill detaches the next word with free slots through a three-level
summary of 64-bit words: `loc` (a bit per free slot), the span's `mask` (a bit
per nonzero `loc` word) and the group's `avail` (a bit per span with a nonzero
`mask`) ([Bitmap hierarchy](design.md#bitmap-hierarchy)). A group describes up
to 64 spans of one class owned by one thread; a thread's groups of a class form
a list by group number, and the lane caches `gc`, the group of the last
detached word.

Free slots move between the bitmaps and the cell a whole word at a time, not
one slot per allocation
([Recycling](decisions.md#recycling-and-free-slot-tracking)). A detached word
serves up to 64 allocations at one bit operation each; a free into the cell's
word sets one bit. The next word is one count-trailing-zeros on `avail` and
one on `mask`. A level changes only when a word below it goes between zero and
nonzero, so most updates touch one word, and the fixed depth bounds the search.
Frees onto the row or into the cell write no span metadata; `used` changes
only when a word or a batch of row slots moves.

A free into the cell costs a multiplication and a non-atomic RMW of the cell's
bitmap. The refill is out of line and carries the housekeeping of later layers:
it posts gathered remote frees, collects posted ones, and runs a pass over
another class ([Refill](design.md#refill)).

## 7. Frees from other threads

A free whose tag names another owner is a remote free. The freeing thread
gathers its remote frees within one `loc` word in a cell of its own, `out`, and
posts the word when a free falls in another word, at its next refill, and at
exit ([Remote frees](design.md#remote-frees)). A post takes one of two forms:

| Post | Shared writes | Ordering |
|---|---|---|
| Queued | One CAS on `tail` of the owner group's bounded MPSC queue, then the entry: block, word index, bits | Bits stored with release, loaded by the owner with acquire |
| Bitmap | `fetch_or` of the bits into the block's `ret` word; if it was zero, of the word's bit into the span's `returned`; if that was zero, of the span's bit into the group's `rpend` | Release; the owner takes each word with an acquire exchange |

A producer tries the queue once; a full or closed queue or a failed CAS makes
it post bits. A bitmap post never fails or retries: it is wait-free. The owner
collects at refills and passes: it reads the queue's head entry and `rpend` of
each group, takes posted words with an exchange, and merges them into its
`loc` words with plain stores. The remote bitmaps have the shape of the owner's:

| Level | Owner's free slots | Remote frees |
|---|---|---|
| Word | `loc`: a bit per free slot | `ret`: a bit per slot freed remotely |
| Span | `mask`: a bit per nonzero `loc` word | `returned`: a bit per nonzero `ret` word |
| Group | `avail`: a bit per span with free slots | `rpend`: a bit per span with posted words |
| Written with | plain stores, by the owner | `fetch_or` by posters, exchange by the owner |

This rejects an atomic free list threaded through the freed objects, and
recycling another thread's slots on the freeing thread's row
([Threads and remote frees](decisions.md#threads-and-remote-frees)). A free
into the gathered word sets a bit in the thread's own record, like a local
free; shared memory is written once per word, not per object; the owner reads
bits, never objects another core wrote. A handed-off object returns to its
owner's spans, so spans can empty and a thread's objects stay in its own spans.

Remotely freed slots are reusable only after the owner collects them.
Unregistered threads that only free make a bitmap post per object. A bitmap
post writes `returned` on the descriptor's line, which the owner also writes. A
small span receiving remote frees touches up to 512 bytes of `ret` words.

## 8. Metadata that outlives every span

Descriptors, tags, bitmaps and groups are arrays in the heap's reservation,
unmapped only by `nalloc_heap_destroy`, which is refused while any thread is
registered. They are named by numbers: a group by its index in `grps`, a span's
place by group and position (`sid`), a group's spans by block number, a queue
entry by block and word, and a span descriptor is an entry of `desc`.

Invariant: nothing a racing thread can reach is freed while the heap lives, so
a thread holding a stale span or group reads and writes it without a fault.
Metadata freed when its span or group empties would need hazard pointers,
epochs or reference counts. The remote-free protocol relies on the invariant:

- A post loads the span's `sid` before its first `fetch_or`. Once the owner has
  collected the bits it may release and reopen the span; the post reads
  nothing after that.
- Consumers tolerate late and stale bits. The owner skips a `ret` word that
  reads zero and a group position that is not occupied, checks each queue entry
  against the span's `owner` and group, and forwards an entry whose span has
  moved as a bitmap post. A group taken again keeps its `rpend`: a stale bit
  costs its new owner at most one look at a span's `returned`.

The shared lists avoid ABA without a reclamation scheme. Abandoned spans
(layer 9) are pushed with CAS and taken whole with one exchange, so no thread
reads the head's successor and swaps it in. The free-group stack `gfree` pops
single entries, so its head carries a change count beside the group number,
and the CAS fails if a group was taken and given back since the head was read
([Groups](design.md#groups)).

The metadata is reserved for the whole heap, the group array for one group per
block plus a fixed reserve. Groups and descriptors cannot be returned to the
kernel apart from the heap.

### Why the threads need no locks

No thread holds anything another thread needs in order to proceed:

| Invariant | Without it |
|---|---|
| Only the owner writes a span's `loc` words, `mask`, `used`, and its group's `avail` and `occ`; row and cell are in its thread slot. | Every owner update needs an atomic RMW. |
| Remote frees are bits, set with `fetch_or` and taken with an exchange. | A link through the object makes posting a CAS loop on a list head. |
| The queue is tried once. | A slow owner stalls every thread that frees into it. |
| Metadata lives as long as the heap and is named by numbers. | A late poster writes freed memory. |
| Shared bitmaps are claimed one word at a time by CAS. | Span opens and large runs serialize on the pool's lock. |
| Lists are pushed, taken whole, or carry a change count. | ABA on single-element pops. |

The CAS loops, on the pool's words and hints, the abandoned lists, `gfree` and
the thread-slot bitmap, are lock-free, not wait-free: a thread retries while
others change the same word.

## 9. Threads coming and going

A registering thread claims, by CAS on a bitmap, the lowest free thread slot: a
fixed-size region of one reservation outside all heaps that holds its record,
a lane per class and the areas of grown rows. Registration copies the whole
record, and a class's lane is cleared at the class's first use
([Thread slots](design.md#thread-slots)). At exit, a thread returns everything
it holds, closes its groups' queues, releases its empty spans and abandons the
rest onto a lock-free list per class. A refill whose own spans have no free
word adopts from its class's list until one has a free word, and abandons the
rest again ([Thread exit](design.md#thread-exit-and-abandoned-spans)).
`nalloc_heap_reset` is the call for a heap that its one remaining thread fills
and drops repeatedly: it returns the caller's record, releases every span and
run of the heap to the pool and keeps the mapping, the key and the caller's
registration, and it is refused while another thread is registered.

Thread slots are reserved once, and a vacated slot's pages are released by the
next purge check. This rejects mapping and unmapping per thread, and a release
at exit, which costs each exiting thread an `madvise` and a TLB shootdown while
the next thread takes the same slot and faults the pages in again. Adoption is
per class and on demand. Adopting every abandoned span would hold free slots
the thread does not use while other threads open spans, and spans would
accumulate across generations of short-lived threads; adopting classes not in
use, or before checking its own spans, would hold spans and their remote frees
without visiting them
([Threads and remote frees](decisions.md#threads-and-remote-frees)).

Registration and exit never map or unmap memory, committed memory follows the
peak number of concurrent threads, a thread that never allocates commits none
of the record, and memory an exited thread leaves is reused by threads of its
classes. Each slot takes a fixed share of address space. Remote frees to an
abandoned span wait until it is adopted or the purge check reaps it.

## 10. Giving memory back

Memory returns to the kernel through three mechanisms, none on a timer or
background thread ([Reclaiming memory](design.md#reclaiming-memory)):

| Mechanism | Trigger | Action |
|---|---|---|
| Pass over a class | A refill, for a class whose span has just emptied, or every eighth refill for the next class in turn | Collects remote frees; returns the class's cell and row to their words unless a grown row is in use; releases empty spans to the pool |
| Retention | Frees to the pool run a purge check at most once per quarter of the delay; an exiting thread that releases many blocks purges at once | Decommits blocks free for longer than the delay with `madvise(MADV_DONTNEED)` |
| Big-slot decommit | A sweep of a span of slots from 8 KiB | Decommits the pages of slots free through three sweeps |

Huge pages back only densely used memory: a thread's further spans of a class
and large runs, not its first span or spans of half a huge page and more. The
huge-page part is purged only in whole huge pages
([Huge-page placement](design.md#huge-page-placement)).

Decommit is by age, not per free. Per-free decommit faults back in what a
shrinking working set is about to reuse, and every `madvise` sends TLB
shootdowns to the CPUs running the process's threads
([Reclaiming memory](decisions.md#reclaiming-memory)). The common paths never
enter the kernel, a burst of frees followed by allocations reuses committed
blocks without page faults, and dense memory on huge pages takes fewer faults
and TLB misses. Free blocks stay resident for the delay, and an idle process
keeps its committed memory until it next frees blocks to the pool.

## 11. Large runs and realloc

A request above 512 KiB is a large run: whole blocks from the pool with one
descriptor of class `LARGE`, classified on free by the same tag load. Each
thread caches one freed run of up to 8 MiB and reuses it for its next request
of the same block count, so alternating allocation and free of one large size
bypasses the pool ([Large runs](design.md#large-runs)); a miss performs the
pool's atomic operations.

`realloc` grows a large run in place by claiming the free blocks after it in
the pool, and an object in a big span by claiming the free slots after it in
the `loc` word, so a doubling buffer is rarely copied. Such a span sets a flag
in its tags, so frees in it take `heap_free_extent`, and the owner's fast path
never loads the descriptor to test for it; spans without multi-slot objects pay
nothing
([realloc and multi-slot objects](design.md#realloc-and-multi-slot-objects),
[realloc](decisions.md#realloc)). Growth in place is limited to one span and
to free slots that are not on a row.

## Page faults

nalloc commits memory only by faults on first touch. It maps memory only when
a heap is created and when the thread slots are reserved, and both
reservations are `MAP_NORESERVE`. It uses no `MAP_POPULATE`, `MADV_WILLNEED`
or `MADV_POPULATE_*`, and touches no page ahead of use. Outside `calloc` and
`realloc`, which write the object, nalloc writes no data page, so every fault
in the data area comes from the program's own access. Decommit is
`madvise(MADV_DONTNEED)`: the mapping stays, and the next touch faults in a
zero page. Nothing is unmapped before `nalloc_heap_destroy`.

| First touch | When | What bounds it | Reference |
|---|---|---|---|
| Block metadata: `route`, `tag`, `desc`, `loc`, `ret`, `freed`, `bits`, `grps` | A block is first used, or a group first taken | Entries are indexed by block and groups by number, so the pages touched follow the blocks and groups ever used; metadata is on small pages and never decommitted, so each page faults once | [Block metadata](design.md#block-metadata) |
| Span data below `split` | The program's first touch of each 4 KiB page | A span hands out the lowest free word and the cell its lowest slot, so a span fills from its start and an unused tail commits nothing | [Bitmap hierarchy](design.md#bitmap-hierarchy) |
| Data from `split` up | First touch of a 2 MiB range, which with transparent huge pages commits all of it | Only dense memory is placed there (below) | [Huge-page placement](design.md#huge-page-placement) |
| Thread record | Registration copies `idle` into the slot | The record shares the slot's first page with the first lanes; a thread that never allocates claims no slot | [Thread slots](design.md#thread-slots) |
| Lanes and rows | A class's first use clears its lane; row entries are written as the row fills | An unused class touches nothing; a grown row's area spans whole pages and fills from its base, so it commits pages up to the depth reached | [The row](design.md#the-row) |
| Fork | The child handler rewrites `bits` up to `top`, the descriptors and tags of the spans it abandons, and the `tail` of each open queue | Copy-on-write faults on those pages, once per `fork`, in the child | [Fork](design.md#fork) |

A decommitted page faults again when it is reused:

| Decommit | Trigger | What bounds the refaults | Reference |
|---|---|---|---|
| Purge by age | A purge check finds blocks free for the retention delay | A block reused within the delay takes no fault; from `split` up only whole, aligned huge pages are decommitted | [The retention delay](design.md#the-retention-delay) |
| Purge at once | An exiting thread, or the reap of a purge check, releases eight blocks or more; `nalloc_heap_retain(0)` | Eight blocks (`CHUNK` / 4) or more; an exiting thread skips it when the delay is never | [Thread exit](design.md#thread-exit-and-abandoned-spans) |
| Big free slots | A slot of a stride from 8 KiB, below `split`, free at three consecutive sweeps | Three sweeps; slots on a row or in a cell are not free in the bitmap; detaching a word clears its marks | [Decommitting free big slots](design.md#decommitting-free-big-slots) |
| Drained grown row | A pass finds the row's depth unchanged since the previous pass; a flush | A row in use changes depth and is not drained; the release never reaches another class's words | [The row](design.md#the-row) |
| Vacated thread slots | The purge check, for slots still free | Not at exit: a thread that registers before the check takes the lowest free slot and its committed pages | [Thread slots](design.md#thread-slots) |
| Shrunk large run | `realloc` to more than half a block | The tail blocks go to the pool and wait for the delay like any free block | [Shrinking](design.md#shrinking) |

Reuse stays on committed pages through three mechanisms. The retention delay
keeps a free block committed for 20 ms, so a burst of frees followed by
allocations takes resident blocks. Each thread's cached large run, up to 8 MiB,
serves the next request of its block count with no pool operation and no
fault; it is outside the pool, so no purge decommits it, and the thread
releases it at exit, `nalloc_heap_collect`, `nalloc_heap_retain`,
`nalloc_heap_reset` and a full pool ([Large runs](design.md#large-runs)). A row returns the most recently
freed slot of its class, and the cell the lowest free slot of its word, so
freed slots, whose pages are committed, are reused before untouched ones.

`calloc` of a large run from the pool zeroes only the blocks whose `freed`
entry is nonzero: blocks freed to the pool since they were first used or last
decommitted. Blocks never used and blocks the purge decommitted read as zero
pages, so `calloc` neither writes them nor faults them in. A run served from
the cached run is zeroed whole, and an object of a size class is always zeroed
with stores, since nothing records whether a slot's pages are zero
([Limits](design.md#limits)).

Huge pages trade faults and TLB misses for resident memory. The blocks from
`split` up are advised `MADV_HUGEPAGE`: with transparent huge pages enabled,
one fault commits 2 MiB and one TLB entry maps it. Memory touched sparsely is
advised `MADV_NOHUGEPAGE`: the metadata, touched per block used; the thread
slots, touched per class used; and the blocks below `split`, which hold a
thread's first span of each class and every span of half a huge page or more,
whose slots are freed one by one. The pool asks for the huge-page part only
once the heap has used 8 MiB of blocks. Big free slots are decommitted only
below `split`, and the purge releases the huge-page part only in whole huge
pages, since khugepaged collapses a partly released huge page into a full one
again ([Huge-page placement](design.md#huge-page-placement)). Every case
counts minor page faults ([Counters](benchmarks.md#counters)).

## Heuristics

Each row is a rule with a tuned constant or threshold. The constants are in
`src/internal.h` and `src/class.h`.

| Rule | Trigger and constant | Workload | Cost when the workload does not match | Shown by |
|---|---|---|---|---|
| Row capacity ([The row](design.md#the-row), [Recycling](decisions.md#recycling-and-free-slot-tracking)) | `ROW` = 64 slots, at most `ROWBYTES` = 4 MiB of slots, at least one | Steady state: a class allocated and freed within 64 objects | Slots on the row count as in use; an idle thread keeps them until a pass | `allocation/local`, `rolling/<size>` |
| Row growth ([The row](design.md#the-row), [Recycling](decisions.md#recycling-and-free-slot-tracking)) | An overflow that is not part of a sequential run, with the class's `dry` bit set by a refill since the last growth or drain; capacity doubles up to `DEEPEST` = 2^18 slots or 4 MiB of slots, for classes below 1 KiB | Batches filled and drained | Eight bytes of committed row per slot held; the first rounds of a new batch size overflow while the row grows | `fill_and_drain`, `allocation/local` at large batches |
| Sequential run ([Local free](design.md#local-free), [Recycling](decisions.md#recycling-and-free-slot-tracking)) | An overflowing free within half the row capacity plus 64 slots of the previous overflowing slot `sp` | Containers drained in address order | A scattered free that lands within reach moves the cell: one word returned, one detached | `fill_and_drain` |
| Eviction ([Local free](design.md#local-free), [Recycling](decisions.md#recycling-and-free-slot-tracking)) | Any other overflow when the row cannot grow: the oldest half of the row, each slot to its own `loc` word | Churn wider than the row | One bitmap update per evicted slot | `rolling/<size>`, `rolling` containers |
| Pass on an emptied span ([Passes over a class](design.md#passes-over-a-class), [Reclaiming memory](decisions.md#reclaiming-memory)) | A span's `used` reaches zero; the next refill of another class runs a pass that sweeps all spans of the class | Phase changes | The refill pays for a full sweep; a class still in use loses its row and cell and refills them | `allocation/phase/0/64`, `pressure_probe` |
| Round-robin pass ([Passes over a class](design.md#passes-over-a-class)) | Every eighth refill (`TICK`), the next class in turn, sweeping `SWEEP` = 8 spans | Classes idle in a live thread; uncollected remote frees | A class in use loses its row and cell; a thread that does not refill runs no pass and keeps its rows | `allocation/phase/0/64`, `floor_probe` |
| Grown row skipped ([Passes over a class](design.md#passes-over-a-class), [Recycling](decisions.md#recycling-and-free-slot-tracking)) | A pass finds the row above its initial capacity and its depth changed since the previous pass (`fill`) | Batches of thousands of objects | A class the thread stopped using holds its slots for one more pass | `fill_and_drain` at 131072 elements |
| Adoption on demand ([Refill](design.md#refill), [Thread exit](design.md#thread-exit-and-abandoned-spans), [Threads and remote frees](decisions.md#threads-and-remote-frees)) | A refill with no free word in its own spans sweeps up to `GROUP` = 64 of them, then adopts from its class's list until one span has a free word, and abandons the rest again | Many short-lived threads | A refill of a class whose spans are full walks up to 64 descriptors; abandoned spans of a class no thread refills wait for the purge check | `larson`, `thread_churn`, `thread_probe` |
| Lowest free thread slot ([Thread slots](design.md#thread-slots)) | Registration takes the lowest free slot; a vacated slot's pages are released by the next purge check | Many short-lived threads | A vacated slot stays committed until a purge check runs | `thread_churn`, `thread_probe`, `floor_probe` |
| Retention delay ([The retention delay](design.md#the-retention-delay), [Reclaiming memory](decisions.md#reclaiming-memory)) | `DELAY` = 20 ms; the purge check runs on a free to the pool, at most once per quarter delay | Bursts of frees, then allocations | An idle process keeps its free blocks until it next frees blocks to the pool; reuse after a purge refaults | `pressure_probe`, `latency` |
| Purge at once ([Thread exit](design.md#thread-exit-and-abandoned-spans)) | An exiting thread, or a purge check's reap, releases at least eight blocks (`CHUNK` / 4) | A thread exits, or a dead thread's spans empty, before the process goes idle | The next thread refaults what it would have reused | `thread_probe`, `larson` |
| Big-slot decommit ([Decommitting free big slots](design.md#decommitting-free-big-slots), [Reclaiming memory](decisions.md#reclaiming-memory)) | Strides from 8 KiB, below `split`, a slot free at three consecutive sweeps | A few hundred big objects replaced at random | A slot reused after decommit refaults; an `madvise` and its TLB shootdowns per slot | `rolling/0`, `pressure_probe` |
| Huge-page placement ([Huge-page placement](design.md#huge-page-placement), [Reclaiming memory](decisions.md#reclaiming-memory)) | `split` at a sixteenth of the heap, 64 MiB to 4 GiB; from it, a thread's further spans below half a huge page and all large runs, once the heap has used 8 MiB of blocks (`DENSE_AFTER`) | Dense memory in large processes | A sparsely used huge page stays resident; free blocks of a partly used huge page are not decommitted | `thread_probe`, `pressure_probe`, `malloc_probe` |
| Cached large run ([Large runs](design.md#large-runs)) | One run per thread, up to `CACHED_RUN` = 128 blocks (8 MiB), reused for the same block count and an alignment of at most a block | Repeated large allocations of one size | Up to 8 MiB per thread committed outside the retention delay; a request of another size goes to the pool | `allocation/local/4000000/1`, `latency` |
| Shrink ([Shrinking](design.md#shrinking), [realloc](decisions.md#realloc)) | A large run that stays above half a block frees its tail blocks; a big-class object or large run moves when the new size is below a quarter of its capacity and at least 1 KiB smaller | Buffers trimmed after use | A copy of the new size; between a quarter and the full capacity the slot stays | `allocation/shrink` |
| Growth ([Growing](design.md#growing), [realloc](decisions.md#realloc)) | A large run claims the blocks after it; a big-class object the free slots after it; an object that moves to more than one block becomes a large run | Growing buffers | An object above one block takes whole blocks and the pool's atomic operations; outgrown slots that end a span stay out of use until it empties | `allocation/resize`, `vectors_growing` |
| Mail queue ([Posting](design.md#posting), [Threads and remote frees](decisions.md#threads-and-remote-frees)) | `MAIL` = 8 entries per group, one CAS attempt, else a bitmap post; an unregistered thread always posts bits | Producer/consumer hand-off | Eight entries resident in every group; a full queue costs a bitmap post of up to three lines | `handoff/<size>/threads:2`, `producer_consumer` |
| Big-stride padding ([Small and big strides](design.md#small-and-big-strides), [Size classes](decisions.md#size-classes)) | Classes from 1 KiB: stride is the size plus 64 bytes | The same offset of many equal big objects, accessed in turn | 64 bytes per slot; aligned requests above 64 bytes take separate plain spans | `allocation/touched`, `vectors_growing` |
| Large runs in small heaps ([Refill](design.md#refill), [Limits](design.md#limits)) | A class from 1 KiB whose span would exceed an eighth of the heap | Small explicit heaps | Each object takes a run of whole blocks | none |

Every constant is fixed at compile time. What adapts is state: a row's
capacity follows its class's batches, passes follow emptied spans, and
adoption and huge-page placement follow what the thread and the heap already
hold. The runtime settings are the heap size (`NALLOC_HEAP_SIZE` for the
process heap, the argument of `nalloc_heap_create`) and the retention delay of
`nalloc_heap_retain`, which `libnalloc.so` does not export.

## The levels together

nalloc is not one allocator applied recursively; each level has its own
mechanism:

| Level | Unit | Taken by | Tracked by | Written by |
|---|---|---|---|---|
| Reservation | one `mmap` per heap | heap creation | `base`, `size` | heap creation |
| Block | 64 KiB | the block pool | `bits`, `freed` | any thread, by CAS |
| Span | the fewest blocks that hold 16 slots | its owner, from the pool | descriptor, `route`, `tag` | the owner |
| Large run | whole blocks | a thread, from its cached run or the pool | descriptor, `route`, `tag` | the allocating thread; any thread frees it |
| Group | up to 64 spans of one class and thread | its owner, from `gfree` | `occ`, `avail`, `rpend`, queue | the owner; others set `rpend` and fill the queue |
| `loc` word | 64 slots of a span | the owner | a bit in the span's `mask` | the owner |
| Cell | one detached `loc` word | the owner | the thread record | the owner |
| Row | slots the owner freed | the owner | `top[c]`, `end[c]` | the owner |

Only the block pool finds and claims runs, and only of blocks. A span is never
split, and a large run is never divided into spans. A multi-slot object is a
run of slots in one `loc` word, claimed by the owner with plain stores in
separate code. What repeats is the three-level summary bitmap, once for the
owner's free slots and once for remote frees (layer 7). The costs of all
layers together are in [Limits](design.md#limits).

## Where a thread can wait

| Where | Who waits, and for what | When |
|---|---|---|
| Closing a group's queue | The exiting thread, for a producer preempted between its CAS on `tail` and the store of its entry; producers never wait for it, they find the queue closed and post bits | Thread exit and `nalloc_heap_detach`, once per group |
| `pthread_once` | Threads that register while the first registration reserves the process heap or the thread slots, or registers the fork handler | The first registrations of the process |
| The system libraries' internal locks | Callers of `pthread_atfork` and `dlsym` | The first registration in the process heap; a failed `new` |
| The kernel | Callers of `mmap` and `madvise`, and page faults, on the memory-map lock and TLB shootdowns | Reservation, purges, trims, row drains, first touch of a page |

## The common paths

`malloc`, `free` and the C++ operators inline the process heap's fast paths
(`flatten` in `preload.c`) and reach the thread record with one load of
`here`. An explicit heap finds its record through a thread-specific key
with a one-entry thread-local cache.

- Allocation: compute the class; pop the row; else take the lowest bit of the
  cell; else refill, out of line ([Refill](design.md#refill)).
- Free by the owner: check the offset against the heap size; load the tag and
  subtract the record's address; push onto the row; else set the slot's bit in
  the cell if the slot is in the cell's word; else spill, out of line
  ([Local free](design.md#local-free)).
- Free by another thread: check the offset and load the tag as above; set the
  slot's bit in `out` if the slot is in the gathered word; else post the
  gathered word and start gathering the new one, out of line
  ([Remote frees](design.md#remote-frees)).

Row and cell are the same for every class up to 512 KiB, so a 64 KiB
allocation takes the same row pop as a 16-byte one. A big class's row holds 64
slots or 4 MiB of slots, whichever is fewer, so a batch of big objects that
fits the row reaches no bitmap.

| Path | Reads | Writes | Shared memory written |
|---|---|---|---|
| Allocation, row | `here`, the class table up to 1 KiB, `top[c]`, the row word | `top[c]` | none |
| Allocation, cell | also the cell's `m`, `p` and `stride` | the cell's `m` | none |
| Free by the owner, row | `here`; the heap's `base`, `size` and `tag`; the block's tag; `top[c]`, `end[c]` | the row word, `top[c]` | none |
| Free by the owner, cell | also the cell's `p`, `len` and `inv` | the cell's `m` | none |
| Free by another thread, gathered word | `here`; the heap's `base`, `size` and `tag`; the block's tag; `out` | `out.m` | none |
| Free by another thread, new word | also `route`, the span's descriptor, the group's `tail` and `head` | `out`; a queue entry and `tail`, or up to three bitmap words | the queue entry and `tail`, or `ret`, `returned` and `rpend` |

On the first five paths every write is to the thread's own slot, none is an
atomic RMW, and the object itself is neither read nor written. What they read
outside the slot is read-mostly: the heap's `base`, `size` and `tag`, written
at heap creation and kept off the cache lines the block pool writes; a block's
tag, written when its span is opened, adopted, abandoned or released, when the
span gains multi-slot objects, and when a large run starts at the block; and
the constant class table.

## How to check it

Compare two release builds with `nbench ab`: pinned, interleaved runs, best of
several repetitions, judged by hardware counters, not wall time alone
([Comparing two builds](benchmarks.md#comparing-two-builds),
[Counters](benchmarks.md#counters)). Instrumented builds are correctness checks
only, and builds that differ in flags are not comparable
([Layout and code generation](decisions.md#layout-and-code-generation)).
[Cases](benchmarks.md#cases) describes each case;
[Allocation pressure probe](benchmarks.md#allocation-pressure-probe),
[Thread memory probe](benchmarks.md#thread-memory-probe) and
[Thread floor probe](benchmarks.md#thread-floor-probe) the probes.

| Property | Cases and probes | What to look at |
|---|---|---|
| Short local paths | `allocation/local` at 16, 176 and 8192 bytes; `allocation/small` | Instructions and cycles per pair |
| One path for every class | `allocation/local` at 8192 and 65537 bytes and `allocation/touched`, against the small sizes | Instructions and cycles per pair |
| Large runs and growth in place | `allocation/local` at 1000000 bytes, `allocation/resize`, `vectors_growing` | Instructions, page faults |
| Bitmaps behind the row | `fill_and_drain` and `rolling` containers, `rolling/<size>` | Instructions, L1d misses |
| No shared lines on local paths | the `threads:N` sweeps of `allocation/local` and `rolling` | Time per operation as the thread count grows |
| Remote frees | `handoff/<size>/threads:2`, `producer_consumer`, `larson`, `false_sharing` | Instructions and L1d misses per object |
| Threads coming and going | `thread_churn`, `thread_probe`, `floor_probe` | Time per thread; resident KiB per thread |
| Retention and release | `pressure_probe`, `allocation/phase/0/64`, `latency` | CPU time together with RSS over live memory; page faults |
