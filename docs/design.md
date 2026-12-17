# Design

This page describes how nalloc works. [Decisions](decisions.md) explains why it
works this way and what dropping each part would cost.

## Overview

nalloc is a small C17 allocator for Linux. Its goals, in order, are minimal
code, speed above jemalloc, tcmalloc and mimalloc, and resident memory
comparable to theirs.

The allocator has four layers:

- A **heap** is one reservation of address space.
- The heap is cut into 64 KiB **blocks**. The block pool hands out runs of
  blocks and takes them back.
- A **span** is a run of blocks that one thread owns and that holds objects of
  one size class. A request too large for any class gets a run of blocks of its
  own, called a **large run**.
- A **slot** is the place of one object in a span.

The source in `src/` has one file per part, and each function is named after its
file:

| File | Contents |
|---|---|
| `heap.c` | Spans, threads, and the allocation and free paths. |
| `pool.c` | A heap's blocks: taking runs, giving them back, and purging them. |
| `region.c` | A heap's reservation. |
| `stack.c` | The thread slots that hold the threads' rows of recycled slots. |
| `class.h` | The size classes. |
| `internal.h` | The types that the files above share. |
| [`heap.h`](../src/heap.h) | The public API. |
| `preload.c` | The malloc ABI and the C++ operators of the preload library. |

## Address space

### The reservation

A heap reserves one range of address space with `MAP_NORESERVE`. Nothing in it
is committed or touched until it is used. The size of the reservation depends on
how the heap is made:

- A heap with a size reserves exactly that size, rounded up to a block. The size
  comes from `heap_create(size)`, or for the process heap from the
  `NALLOC_HEAP_SIZE` environment variable. It must be between 1 MiB and 128 TiB.
  The heap never hands out more than its size, so the size is a hard memory
  budget.
- A heap without a size reserves 256 GiB if it is the process heap and 16 GiB
  otherwise. If the mapping fails, the heap halves the size and tries again,
  down to 1 GiB.

The base of the heap is aligned to the largest power of two, up to 1 GiB, that
fits in the size.

### Small pages and huge pages

The reservation has two parts:

- The first part is a sixteenth of the heap, at least 64 MiB and at most 4 GiB.
  It stays on small pages (`MADV_NOHUGEPAGE`), and so does the metadata.
- The rest of the heap asks for huge pages (`MADV_HUGEPAGE`). If fewer than four
  huge pages would fit in it, the heap has no huge part at all.

Huge pages save page faults and TLB misses where memory is used densely. Where
it is not, they cost memory. The first touch of a 2 MiB range commits all of it,
and the kernel's huge-page collector fills a partly returned huge page again.
The heap therefore puts memory on huge pages only where it has shown that it is
used densely:

- A thread's first span of each class stays on small pages. Many threads with
  little data each have only these spans, and they write little of them.
- A thread's further spans of a class, and all large runs, go to the huge part.
  This starts once the heap has used 8 MiB. In a smaller process, one mostly
  empty huge page would be a large share of its memory.
- A span of half a huge page or more stays on small pages in every case. These
  are the spans of the classes from 64 KiB. Their slots are freed one at a time,
  and a huge page would keep all of them resident while any one is in use.

When one part is full, the pool takes blocks from the other. Free blocks of the
huge part go back to the system only as whole huge pages, that is, as 32 blocks
that have all been free for the retention delay. This leaves the collector
nothing to fill again. The free blocks of a partly used huge page stay resident
for reuse.

### Blocks and per-block arrays

The heap is cut into 64 KiB blocks. Eight arrays sit beside the blocks, in the
metadata. Like the blocks, they are not touched until a block is used.

| Array | Entries | Contents |
|---|---|---|
| `route` | one per block | The span that owns the block. |
| `tag` | one per block | The owner's record address plus the class (below). |
| `desc` | one per block | The 64-byte descriptor of a span or large run that starts at the block. |
| `ret` | one per block | 64 words (512 bytes) of returned-slot bits for a span that starts at the block. |
| `loc` | one per block | 64 words (512 bytes) of free-slot bits for a span that starts at the block. |
| `freed` | one per block | When a free block was freed, in milliseconds, or 0 if it is clean. |
| `bits` | one bit per block | Which blocks are in use. |
| `grps` | one per block, and 4096 more | The groups of spans (see [Free slots](#free-slots)), numbered from 1. |

When a span is released, only the `route` entry of its first block is cleared.
Fork recovery reads that entry to find the spans that exist. The other entries
still name the old span, but nothing reads the entry of a free block.

Groups that are given back are chained on a free list under a spin lock.

The `tag` entry of a block is the address of the owning thread's record, plus
the class of the span, plus 64 if the span has objects of several slots (see
[realloc](#realloc-and-objects-of-several-slots)). Thread records are aligned to
128 bytes, so the low seven bits of the address are zero and leave room for the
class and the 64. A free subtracts the address of its own thread's record from
the tag. That one load tells it three things:

- If the difference is below 64, the thread owns the span, and the difference is
  the class. This is the common path.
- Otherwise, if the 64 is set, the span has objects of several slots, and the
  free takes a separate path. Because the 64 makes the difference 64 or more,
  this holds for the owner's frees too, so the common path never reads the span
  to find out.
- Otherwise, the slot is not the thread's own, and its class is the low six bits
  of the tag.

### Finding a pointer's span

A pointer finds its span with `route[(p - base) >> 16]`. A pointer outside the
heap fails the address check before that, so `free(NULL)` and pointers from
other allocators do no harm.

## Size classes and spans

### Classes

A size class is a stride, the distance from one slot to the next. The classes
are 16 to 128 bytes in steps of 16, then four per power of two up to 512 KiB.
That makes 56 classes, at most 25% apart.

A span holds slots of one class. It has sixteen slots or one block, whichever is
larger. A new span has every slot free.

To find the number of a slot, the allocator multiplies the slot's offset in the
span by the span's reciprocal of the stride, `ceil(2^48 / stride)`, and shifts
the product right by 48 bits. Within a span this gives the exact quotient
without a division.

### Small and big strides

Two kinds of span share one descriptor layout:

- **Small strides** are below 1 KiB, and their spans are one block. Free slots
  are bits in the block's `loc` words, one bit per slot. The descriptor's `mask`
  word has a bit for each `loc` word that has any free slot. Remote frees arrive
  as bits in the block's `ret` words, and the descriptor's `returned` word has a
  bit for each `ret` word that has any.
- **Big strides** are 1 KiB and up. A span of them has at most 64 slots, so the
  first `loc` word and the first `ret` word hold all of them. The span uses some
  of its other `loc` words for its own purposes: words 1 to 3 for
  [trimming](#trimming-big-slots), word 4 for extents and word 5 for kept slots
  (see [realloc](#realloc-and-objects-of-several-slots)).

### Padding of big strides

A big stride is the class size plus one cache line (64 bytes). Big class sizes
are multiples of 1 KiB, and equal sizes a power of two apart would put the start
of every slot in the same cache set. Code that walks the same offset in many
equal objects in turn would then evict its own lines. With the padding, slots
one stride apart start in different cache sets.

### Large runs

A request above 512 KiB gets a large run: whole blocks, with one `route` entry
and one descriptor. The run comes from the block pool, and a free gives it
straight back.

A thread keeps one freed large run of up to 8 MiB for its next request of the
same number of blocks. A large size that is allocated and freed in turn then
stays out of the pool. While the thread keeps a run, the other runs it frees go
back to the pool.

## Free slots

Nothing is ever written into a freed object, and no free list runs through freed
memory. A use after free therefore cannot corrupt the allocator, and allocation
never follows a pointer into cold memory. Free slots are bits.

### Levels

The bits are kept in levels. Each level is a word of bits with one bit for each
child that has something free:

| Level | What a bit stands for |
|---|---|
| A `loc` word | A free slot. A word covers 64 slots of a span. |
| A span's `mask` | A `loc` word with a free slot. |
| A group's `avail` | A span with a word to take. |

A **group** covers up to 64 spans of one class of one thread. Besides `avail`,
it has `occ`, with a bit for each place in use, and `blk`, the first block of
each span. A thread's groups of one class form a chain. Groups live in the heap,
not in the thread's record. A thread that gives back another thread's slot can
therefore reach the owner's group without the owner's record.

On top of these levels, the thread holds a row and a cell for each class.

A thread takes and gives back whole words. Allocation takes the first word with
free slots: `ctz` on the group's `avail` finds the span, and `ctz` on the span's
`mask` finds the word.

### The row

The **row** of a class holds recycled slots as pointers. These are slots that
the thread freed and will hand out again. The row lies in the thread's slot of
the reservation (see [Threads](#threads)). The thread's record holds `top` and
`end` for each class: the row holds the slots below `top` and has room up to
`end`.

The row serves the slot just freed to the next allocation, which no bit search
does as cheaply.

The word below each row is never written, so it reads NULL. Allocation pops the
word below `top` and finds the row empty when that word is NULL. A free compares
`top` with `end`. Each check is one load, and there is no count.

A row starts with room for 64 slots, or for fewer if 64 slots would be more than
4 MiB. The row of a class below 1 KiB can deepen, up to 262144 slots or 4 MiB of
slots, whichever is fewer. It deepens when a free overflows it and the class has
run out of slots since the row last overflowed. The row then doubles instead of
giving slots back. A container that is filled and drained in batches thus comes
to have a row that takes back every slot of a batch, in any order, without a
lookup, and hands them out again.

The first 64 words of every class's row lie together at the start of the thread
slot. A thread that uses a few classes touches a page or two for all of them. A
row that deepens past 64 slots moves to an area of its own, and moves back to
the first words when its slots are given back. A row is used from the bottom up,
so a thread pays only for the depth it uses. When a row returns to its starting
depth, the pages of the rest go back to the system.

### The cell

The **cell** of a class holds the free slots of one `loc` word as bits. With the
bits it keeps the address of the word's first slot, the length of the word in
bytes and the reciprocal of the stride. Allocation takes the lowest bit. A free
of a slot in the cell's word sets its bit. The span counts the cell's slots as
in use until the cell is given back.

## Threads

### Thread slots

When a thread registers with a heap, it claims a thread slot in one reservation
outside all heaps. The slot holds the thread's rows for that heap, and, for a
heap other than the process heap, the thread's record. The reservation is made
once, for 65536 slots, and the count is halved while the mapping fails. It is on
small pages, it is not touched until a class is used, and it is not part of any
heap's budget.

A bit per slot marks the slot in use. A thread claims the lowest free slot and
clears its bit at exit. Threads that come and go never map or unmap anything,
and the memory touched follows the most threads alive at once and the classes
each of them uses.

When a thread exits, the pages of a record in its slot go back to the system, so
the next thread that claims the slot finds a zeroed record. A record is never
initialised as a whole, because that would touch all of it.

### The thread record

The record holds a thread's state in one heap: the `top` and `end` of every row,
the cells, the group chains and the rest.

- For the process heap, the record is a `_Thread_local` variable. It starts with
  every class's `top` just above one shared NULL word, so the thread's first
  allocation finds every class empty, refills, and registers there. `malloc` and
  `free` compute the record's address once and reach every field from it.
- For any other heap, the thread finds its record through a `pthread` key, with
  a one-entry thread-local cache.

## Allocation and free

### Allocate

1. Pop a slot from the class's row.
2. Otherwise, take the lowest bit of the class's cell.
3. Otherwise, refill.

### Refill

A refill runs once each time the row and the cell of a class are both empty. It
does these steps in order:

1. Register the thread with the heap, if it is not registered yet.
2. Post the remote frees the thread has gathered (see [Remote
   frees](#remote-frees)).
3. Let one other class have a pass (see [Returning memory](#returning-memory)).
4. Take what other threads returned to the class.
5. Gather: take the first word with free slots as the new cell. If no span of
   the class has a word to take, adopt abandoned spans of the class (see [Thread
   exit](#thread-exit-and-abandoned-spans)). If there are none, open a new span.

### Free

A free reads the block's tag. If the caller owns the span, the free pushes the
slot onto the class's row. When the row is full:

1. A slot in the cell's word sets its bit in the cell.
2. Any other slot spills, in one of three ways:
   - If the slot is within reach of the last slot that spilled, it is part of a
     run of frees in address order. The reach is half a row plus one word of
     slots. The cell moves to the slot's word: it takes that word's free bits
     and gives the old cell back. The row is left alone.
   - Otherwise, if the class has run out of slots since the row last overflowed,
     and the row can go deeper, the row deepens and takes the slot.
   - Otherwise, the oldest half of the row goes back, each slot to its own word,
     and the new slot goes on the row.

Giving a slot back to a word the thread owns sets the slot's bit. If the word
had no free slot, the free also sets the word's bit in the span's `mask`. If the
span had no free word, it sets the span's bit in the group's `avail`. The slot
is then counted out of the span. When no slot of a span is in use any more, the
thread marks the span's class in a per-thread mask of emptied classes.

None of this takes a lock. A free that goes onto the row writes nothing to the
span.

## Remote frees

A remote free is a free of a slot that another thread owns. Each span records
its owner, and a remote free never touches the span itself.

The freeing thread gathers its remote frees that fall in one word into a cell of
its own. It posts that cell when a free needs another word, at its next refill,
on flush and at exit. Until the cell is posted, its slots stay in use.

A post takes one of two forms:

- A **queue post** is one entry in the queue of the owner's group: the span's
  block, the word and the bits. The owner checks the queue with one load per
  group at each refill and each pass. A batch handed from one thread to another
  thus costs the owner one cache line that it has to wait for, not three.
- A **bit post** is up to three atomic ORs. The first goes into the word's `ret`
  bits. If that word had no bits, the second goes into the span's `returned`. If
  that was empty, the third goes into the group's `rpend`, which the owner
  checks with one load per group. A bit post spreads contention over several
  cache lines and never waits.

The queue holds 32 entries. It has many writers, and the owner is its only
reader. A writer tries the queue once. It makes a bit post instead if the queue
is full or closed, if the span has no owner, or if another writer moves the
queue's tail at the same moment. A thread that is not registered with the heap,
one that only frees, makes a bit post for each slot, because a queue entry per
object costs the owner more than three ORs.

The owner checks each entry when it reads it. If the span has gone to another
owner or group in the meantime, the owner makes a bit post of the entry instead.

The queue lives in the group, in the heap, and not in the owner's record. For
the process heap the record is thread-local storage, which is gone once the
thread is. A post therefore reaches only memory that stays.

A post reads the span's group before its first OR. As soon as the owner has the
returns, it may release the span and open it again. After its last OR, a post
therefore reads nothing but the group it already has.

A remote free never writes into the freed object, so the owner never reads
memory that another core has written. The freeing thread does not keep the slot
on its own row either (see [Decisions](decisions.md#threads-and-remote-frees)).

## Thread exit and abandoned spans

At exit, or on `heap_detach`, a thread does the following:

1. It posts its gathered remote frees and gives back its kept large run.
2. It gives back its rows and its cells.
3. It closes the queue of each of its groups after reading the queue to its end.
   Closing waits for a writer that has taken an entry and not yet filled it.
   Later writers find the queue closed and make bit posts.
4. It releases its empty spans.
5. It abandons its other spans on the list of their class. The list of abandoned
   spans is a lock-free stack that a thread empties with one exchange.

If the thread gives back eight blocks or more as it exits, it also gives every
free block of the heap back to the system at once, without waiting out the
retention delay, unless the delay is set to never. There is no timer, and a
thread that leaves with much memory idle may be the last one to free.

A refill whose own spans have no word to take adopts abandoned spans. It takes
only spans of the class it needs, and only until one of them has a word to take.
It leaves the rest for other threads:

- A thread that took them all would hold room it does not use, while the other
  threads opened spans of their own. Those spans would pile up across rounds of
  threads that come and go.
- A thread that took the spans of classes it does not use, or adopted before it
  looked at its own spans, would hold those spans, and the returns posted to
  them, without ever visiting them.

Returns to an abandoned span accumulate until a thread adopts it, or until the
next purge check (see [The block pool](#the-block-pool)). That check takes the
list of every class, applies the returns, releases the spans that the returns
emptied, and puts the rest back. Without the check, a span whose last objects
other threads free after its owner has gone would hold its blocks for as long as
no thread of its class refilled. If the check releases eight blocks or more, the
purge that follows gives back every free block without waiting out the delay.

## realloc and objects of several slots

### Shrinking

A request that fits the current capacity keeps the pointer. A shrink can also
give memory back:

- A large run that shrinks to more than half a block gives its tail blocks back
  to the pool and stays in place.
- A large run that shrinks to half a block or less, and an object of a big
  class, move when the new size is below a quarter of the capacity and at least
  1 KiB smaller. The object is copied, only up to the new size, into a slot of
  the new size, and the old slot or run is freed.
- Every other shrink leaves the object where it is. An object of a class below
  1 KiB never moves when it shrinks.

### Growing

A growing request tries these in order:

1. A large run grows in place when the blocks after it are free. It claims them
   in the pool like any run.
2. An object of a big class grows in place when the slots after it in its span
   are free (below).
3. Otherwise, realloc allocates, copies the old capacity and frees the old
   object. When the new size is more than a block, the new object is a large
   run, so that its next growth can be in place.

A buffer that keeps doubling is therefore rarely copied. Passes over the class
of an outgrown slot let its emptied spans go.

### Objects of several slots

An object of a big span can own several neighbouring slots. This is how it grows
in place.

**Extent bits.** The span's extent word is `loc` word 4 of its first block. Bit
k of the extent word is set when slot k continues the object in the slot before
it. An object therefore consists of its first slot and the slots after it whose
extent bits are set. Its usable size is the number of those slots times the
stride. A big span needs only `loc` word 0 for its free slots, so word 4 has no
other use.

**Claiming slots.** Only the thread that owns the span may claim slots or change
the extent word. When realloc grows an object, it needs the slots between the
end of the object and the end of the new size. Each of them must be free, either
in the span's free word or in the owner's cell. If they all are, realloc takes
them out of the word or the cell and sets their extent bits. The first time this
happens in a span, 64 is added to the tag of each of its blocks.

**Freeing.** With the 64 in the tag, every free in the span takes a separate
path, the owner's frees too. That path reads the extent word to find the
object's slots and gives all of them back:

- If the caller owns the span and the object has one slot, the slot is freed in
  the usual way.
- If the caller owns the span and the object has several slots, it clears the
  extent bits of the object's slots and gives the slots back to its cell, if the
  cell holds this span's word, and otherwise to the word. An object of several
  slots never goes on a row.
- Any other thread posts all of the object's slots to the owner and leaves the
  extent word alone. Whoever applies the returns to the span, the owner or the
  purge check, clears the extent bits of the slots it frees.

**Moving an object.** An object cannot grow in place when a slot it needs is in
use or when the new size would reach past the end of the span. realloc then
copies it. When the caller owns the span, the old slots go back to the span's
free word, not onto the row, unless they are kept (below). On the row, the slot
would be the next one handed out while the neighbour that stopped its growth is
still in use.

**Kept slots.** If the new size would reach past the end of the span, the old
slots are not given back at all. They are marked in the span's kept word, `loc`
word 5, and stay out of use until the span is empty. Given back, they would be
the next object's slots, which could not grow either, and the same would happen
to every later object of the class. Kept slots count as in use, and a span whose
only slots in use are kept ones counts as empty.

## Returning memory

### Passes over a class

A **pass** over a class does three things:

1. It takes what other threads returned to the class.
2. It gives the class's cell and row back to their words, with an exception
   described below.
3. It sweeps the class's spans. A sweep of a span applies its returns, releases
   the span to the block pool if it is empty, and otherwise trims it (see
   [Trimming big slots](#trimming-big-slots)).

Released blocks stay resident in the pool, where any class can reuse them, until
the retention delay has passed.

Every refill may give one other class a pass:

- If a class is marked in the mask of emptied classes, the next refill of
  another class gives it a pass that sweeps all of its spans.
- Otherwise, every eighth refill gives the next class in turn a pass that sweeps
  eight of its spans.

So a class that is idle lets its memory go, and buffers that grow through the
classes by realloc reuse the blocks of one class in the next. A class in use
keeps the spans it has words in. The pool, not the span, keeps memory for a
class that comes back.

A pass leaves the row and the cell alone if the row is deeper than it started
and its `top` has moved since the last pass. Otherwise a class that is still
filling and draining batches would lose its slots at every pass. If the row has
not moved, the pass gives it back and the row returns to its starting depth.

### Trimming big slots

Spans of big slots, from 8 KiB, give back the pages of free slots while the span
lives. Such a span has one word of free bits. `loc` words 1 to 3 record which
slots were free at the last sweep, which were free at the one before, and which
have given their pages back. A sweep gives back the pages of slots that have
been free at three sweeps in a row, with `MADV_DONTNEED`, and notes them. Taking
a slot again clears its note. Nothing is written into a free slot, so its
released pages can come back as zero pages.

Only spans on small pages are trimmed, because a partial release would split a
huge page. Slots on a row or in a cell are not free in the bitmap, so they keep
their pages.

### The block pool

The block pool is the heap's bitmap of blocks in use (`bits`), and it has no
lock:

- A run is claimed one word at a time, with a compare-and-swap of its bits in
  each word. If any word of the run turns out to be taken, the claim is undone.
- A run is given back by clearing its bits.
- The search is first fit from a hint, the lowest block that may be free. Giving
  back lowers the hint and taking advances it. The search looks first in the
  part wanted, from that part's own hint, and then anywhere. A run that fits
  nowhere else can therefore cross the split between the parts.

### The retention delay

Each block records when it was freed. A free block stays resident for 20 ms, so
that a burst of frees followed by allocations does not fault it back in. When
blocks are given back to the pool, the pool also runs a purge check, at most
once per quarter of the delay (5 ms). The purge gives every free block older
than the delay back to the system with `madvise(MADV_DONTNEED)`. The mapping
stays and only the pages go. A block used again later faults its pages back in,
one page at a time.

There is no timer and no background thread. An idle process keeps what it holds
until it next gives blocks back, except for the exiting threads described in
[Thread exit](#thread-exit-and-abandoned-spans).

`heap_retain(ms)` first does what `heap_collect` does for the calling thread. It
then sets the delay (`SIZE_MAX` means never) and gives back the blocks already
older than it. `heap_retain(0)` gives everything back at once.

## Alignment, C++ and fork

### Alignment

Alignments up to 16 bytes need nothing extra. For an alignment above 16 bytes
and up to 64 KiB, and a size up to 512 KiB, the size is rounded up to a multiple
of the alignment and takes its class, or a large run if the rounded size is
above 512 KiB. Every class size at least as large as the alignment is a multiple
of it, and spans start on a block, so the slot is aligned.

Padded big strides keep only 64-byte alignment. A request in a big class aligned
to more than 64 bytes therefore takes the newest recycled slot of the class if
that slot happens to be aligned. Otherwise it takes a slot from one of the
thread's plain spans, whose stride is the class size without padding. Plain
spans take no part in the masks of spans with words to take.

Any other aligned request takes a large run placed on the alignment. The
alignment can be up to the base's own alignment, which is 1 GiB in heaps of
1 GiB and more.

### C++

The preload library defines `operator new` and `operator delete` in their
scalar, array and sized forms. They go to the same fast paths as `malloc` and
`free`, inlined into each entry point. They do not go through libstdc++'s
wrappers, which add a call and their own checks to every `new` and `delete`
pair. When `new` fails, it calls libstdc++'s own operator, which calls the new
handler and throws. The aligned and nothrow forms stay in libstdc++ and reach
the preloaded `malloc` and `free`.

### Fork

Only the calling thread exists in the child of a fork, so nothing is in flight
there. A fork handler reclaims what the other threads held:

- It rebuilds the block bitmap from the spans and runs that exist. This frees
  the blocks that the vanished threads had claimed.
- It abandons their spans, so that the child adopts and reuses them.

Some things stay lost in the child:

- the rows and cells of the vanished threads, whose slots count as in use in
  their spans;
- their thread slots, which the handler cannot tell apart from the caller's own
  slots in other heaps;
- the large run each of them kept.

Only the process heap has a fork handler.

## Limits

- **The address space is fixed when the heap is made.** A request that finds no
  free run first gives back the calling thread's kept run, recycled slots and
  empty spans, and then tries again. What other threads hold idle still counts
  against the size.
- **A heap below 1 MiB is refused,** because each class in use takes at least
  one block. In a small heap, a class whose span would take more than an eighth
  of the heap takes whole-block runs instead. In a 1 MiB heap, these are the
  strides above 8 KiB.
- **A large run has fewer than 2^24 blocks** (1 TiB). This matters only in
  larger heaps.
- **`heap_destroy` does not count live allocations.** It refuses while threads
  are registered, but destroying a heap invalidates every allocation in it.
- **Spans take at least 64 KiB of address space.** A process with many threads
  and classes reserves more address space than it touches.
- **`calloc` of a large run zeroes only the blocks written since they were
  created or last given back.** A run whose blocks were freed within the delay
  is zeroed by writing to it. Giving its pages back instead would make them
  fault in again if the program uses them.
- **A large run costs four atomic read-modify-writes in the pool:** the claim,
  the hint, the give-back, and the search hint again. A lock would cost two.
- **The requested size is not recorded.** A growing `realloc` therefore copies
  the whole capacity of the old slot, up to 25% more than the request. Eight
  classes per power of two would copy less, but would raise resident memory with
  many threads, because each thread would hold partly used spans in twice as
  many classes.
- **Growth in place is limited.** A slot of a class below 1 KiB never grows in
  place. An object of a big class grows only as far as its span goes, and only
  while the slots after it are free in the word or in the owner's cell, not on a
  row. Another thread's object, an object whose next slot is in use, and an
  object that would reach past the end of its span are copied. The copy goes
  into a slot of the class of the new size, or into a large run when the new
  size is more than a block, and the run can then grow in place. The slots of an
  outgrown object that would reach past the end of its span stay out of use
  until the span is empty.
- **Frees that the row cannot hold cost more than a free list.** Such a free
  does bit arithmetic where a free list through the slots would do two stores,
  and a free into the cell does a multiplication and a read-modify-write.
  Containers that fill and drain more objects of one class than the deepest row
  holds, 262144 slots, pay this cost. So do the first rounds of a new batch
  size, while the row deepens to fit it.
- **An idle thread keeps its rows and cells.** A thread that stops allocating
  without exiting keeps a row and a cell for each class, counted as in use in
  their spans, until one of its refills gives that class a pass. A deep row
  whose `top` moved since the last pass stays for one pass more.
- **Each thread slot is about 38 MiB of address space.** A process whose address
  space is limited to less than 64 times that cannot hold the rows of its
  threads.
- **Small spans touch their bit arrays.** A small span that receives remote
  frees touches up to 512 bytes of `ret` words, and one with free slots up to
  512 bytes of `loc` words.
