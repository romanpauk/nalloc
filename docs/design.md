# Design

This page describes the structure of nalloc. [Decisions](decisions.md) gives the
reason for each choice and the cost of dropping it.

## Overview

nalloc is a C17 memory allocator for Linux. Its goals, in priority order, are
minimal code, higher throughput than jemalloc, tcmalloc and mimalloc, and a
resident set size comparable to theirs.

The allocator is built from four units:

- A **heap** (`nalloc_heap`) is one `mmap` reservation of address space. It
  holds the metadata arrays, followed by the data area that starts at `base`.
- A **block** is a 64 KiB unit of the data area (`BLOCK`). Block i starts at
  `base + (i << 16)`. The block pool allocates and frees runs of contiguous
  blocks.
- A **span** is a run of blocks that one thread owns and that is divided into
  slots of one size class. Its descriptor is the 64-byte `span` struct at
  `desc[i]`, where i is the span's first block. A request above the largest
  class is served by a **large run**: a run of blocks with a descriptor of class
  `LARGE` and no slots.
- A **slot** is one fixed-size element of a span, `stride` bytes long. Slot k
  starts `k * stride` bytes after the span's first block. An object occupies one
  slot, or several consecutive slots (see
  [Multi-slot objects](#multi-slot-objects)).

The source in `src/` has one file per component. Internal function names carry
their file's name as a prefix, for example `pool_take` in `pool.c`. The public
functions carry the prefix `nalloc_heap_`.

| File | Contents |
|---|---|
| `heap.c` | Spans, thread records, and the allocation and free paths. |
| `pool.c` | The block pool: allocation, freeing and purging of block runs. |
| `region.c` | The reservation of a heap's address space and metadata. |
| `stack.c` | The thread slots, which hold each thread's rows. |
| `class.h` | Size classes, strides and stride reciprocals. |
| `internal.h` | The types and constants that the files above share. |
| [`include/nalloc/nalloc.h`](../include/nalloc/nalloc.h) | The public API. |
| `preload.c` | The malloc ABI and the C++ operators of the preload library. |

## Address space

### Reservation

A heap reserves its address space with one anonymous `mmap` with
`MAP_NORESERVE`. The reservation commits no memory; a page is committed when it
is first touched. The reservation size depends on how the heap is created:

- A sized heap reserves exactly its size, rounded up to a multiple of the block
  size. The size comes from `nalloc_heap_create(size)` or, for the process heap,
  from the `NALLOC_HEAP_SIZE` environment variable. It must be between 1 MiB and
  128 TiB. The heap never allocates beyond its size, so the size is a hard
  memory limit.
- An unsized heap reserves 256 GiB for the process heap and 16 GiB otherwise.
  If `mmap` fails, the heap halves the size and retries, down to 1 GiB.

`base` is aligned to the largest power of two that is at most 1 GiB and at
most the heap size.

### Huge-page placement

Block `split` divides the data area into two parts:

- The blocks below `split` are a sixteenth of the heap, at least 64 MiB and at
  most 4 GiB. They are advised `MADV_NOHUGEPAGE`, as is the metadata.
- The blocks from `split` up are advised `MADV_HUGEPAGE`. If fewer than four
  huge pages fit above the small-page part, `split` equals the block count and
  the heap has no huge-page part.

Huge pages reduce page faults and TLB misses where memory is used densely.
Where it is used sparsely, they increase the resident set size. The first touch
of a 2 MiB range commits all of it, and khugepaged collapses a partly released
huge page into a full one again. The heap therefore places memory on huge pages
only where its use has proven dense:

- A thread's first span of each class is allocated below `split`. Threads with
  little data have only these spans, and they touch a small part of them.
- A thread's further spans of a class, and all large runs, are allocated from
  `split` up. This starts once the heap has used 8 MiB of blocks
  (`DENSE_AFTER`). In a smaller process, one sparsely used huge page would be a
  large fraction of its resident set.
- A span of half a huge page or more is always allocated below `split`. These
  are the spans of the classes from 64 KiB. Their slots are freed individually,
  and a huge page would keep all of them resident while any one is in use.

When one part has no free run, the pool allocates from the other. The purge
decommits free blocks from `split` up only as whole, aligned huge pages: 32
blocks that have all been free for the retention delay. khugepaged then finds
no partly released huge page to collapse. The free blocks of a partly used huge
page stay committed and are reused.

### Block metadata

The metadata holds eight arrays indexed by block number. Like a block, an entry
is not touched until its block is used.

| Array | Entry | Contents |
|---|---|---|
| `route` | `span *` per block | The descriptor of the span that owns the block. |
| `tag` | 64-bit word per block | The owner's record address plus the class (below). |
| `desc` | 64-byte `span` per block | The descriptor of a span or large run that starts at the block. |
| `ret` | 64 words (512 bytes) per block | The remote-free bitmap of a span that starts at the block. |
| `loc` | 64 words (512 bytes) per block | The free-slot bitmap of a span that starts at the block. |
| `freed` | 32-bit word per block | The time a free block was freed, in ms; 0 if it is clean. |
| `bits` | one bit per block | The block-pool bitmap: a set bit marks a block in use. |
| `grps` | `grp` per block, plus 4096 | The groups (see [Bitmap hierarchy](#bitmap-hierarchy)), numbered from 1. |

Releasing a span clears only the `route` entry of its first block. Fork recovery
scans that entry to find the existing spans. The other entries still point to
the released descriptor, but no code path reads the entry of a free block.

Groups that threads give back are kept on a lock-free LIFO list (`gfree`). Its
head is one 64-bit word: the first group's number in the low half and a count
of changes in the high half, so a compare-and-swap fails if the group was taken
and given back since the head was read. A free group's queue is closed and
empty, so its `tail` holds the link to the next free group, and the queue
reopens at its `head`. When the list is empty, a group never used is taken by
an atomic increment of `gtop`.

The `tag` entry of each block of a span is the address of the owner's thread
record, plus the class, plus 64 if the span contains multi-slot objects (`ext`;
see [Multi-slot objects](#multi-slot-objects)). Thread records are aligned to
128 bytes, so the low seven bits of the address are zero and hold the class and
the 64 flag. A free subtracts the address of the caller's record from the tag.
One load and one subtraction classify the free:

- If the difference is below 64, the caller owns the span, and the difference
  is the class. This is the fast path.
- Otherwise, if bit 6 (the 64 flag) is set, the span contains multi-slot
  objects, and the free takes a separate path. The flag makes the difference 64
  or more for the owner's frees too, so the fast path never loads the span
  descriptor to test for it.
- Otherwise, the caller does not own the span, and the class is the low six
  bits of the tag.

### Pointer-to-span lookup

The span of a pointer p is `route[(p - base) >> 16]`. Before the lookup, the
unsigned offset `p - base` is compared with the heap size. NULL and pointers
from other allocators fail this check, so `free` ignores them.

## Size classes and spans

### Size classes

A size class is defined by its stride, the distance in bytes from one slot to
the next. The classes are 16 to 128 bytes in steps of 16, then four per power
of two up to 512 KiB. This gives 56 classes, adjacent ones at most 25% apart.

A span holds slots of one class. It has 16 slots or one block, whichever is
larger. A new span has every slot free.

The slot index of a pointer is computed without a division. The pointer's
offset in the span is multiplied by the span's fixed-point reciprocal of the
stride, `inv = ceil(2^48 / stride)`, and the product is shifted right by 48
bits. For offsets within a span, the result is the exact quotient.

### Small and big strides

Both kinds of span use the same descriptor layout:

- **Small strides** are below 1 KiB, and their spans are one block. Free slots
  are a bitmap in the block's `loc` words, one bit per slot. The descriptor's
  `mask` has a bit for each nonzero `loc` word. Remote frees set bits in the
  block's `ret` words, and the descriptor's atomic `returned` word has a bit for
  each nonzero `ret` word.
- **Big strides** are 1 KiB and up. A span of them has at most 64 slots, so
  `loc` word 0 and `ret` word 0 hold all of them. The span uses other `loc`
  words of its first block as metadata: words 1 to 3 for
  [decommitting free slots](#decommitting-free-big-slots), word 4 as the extent
  word and word 5 as the kept word (see
  [Multi-slot objects](#multi-slot-objects)).

### Cache-set padding of big strides

A big stride is the class size plus one cache line (64 bytes). Big class sizes
are multiples of 1 KiB. Without padding, a power-of-two stride would place the
start of every slot in the same cache set. Code that accesses the same offset
in many equal-sized objects in turn would then evict its own lines through
cache set conflicts. With the padding, slots one stride apart start in
different cache sets.

### Large runs

A request above 512 KiB (`MAX_FIXED`) is served by a large run: whole blocks,
with one `route` entry and one descriptor at the first block. The run is
allocated from the block pool, and freeing it returns it to the pool directly.

Each thread caches one freed large run of up to 8 MiB (`spare`) and reuses it
for its next request of the same block count. Alternating allocation and free
of one large size then bypasses the pool. While `spare` is occupied, the other
large runs that the thread frees return to the pool.

## Free-slot tracking

Nothing is ever written into a freed object, and no free list is threaded
through freed memory. A use after free therefore cannot corrupt allocator
metadata, and allocation never loads a pointer from cold memory. Free slots are
bits.

### Bitmap hierarchy

Free slots are tracked in a three-level bitmap hierarchy. Each level is a
64-bit word with one bit per child that has a free slot:

| Level | A set bit means |
|---|---|
| A `loc` word | The slot is free. A word covers 64 slots of a span. |
| A span's `mask` | The `loc` word has a free slot. |
| A group's `avail` | The span has a `loc` word with a free slot. |

A **group** (`grp`) describes up to 64 spans of one class owned by one thread.
Besides `avail`, it has `occ`, with a bit per occupied position, and `blk`, the
first block of the span at each position. A thread's groups of one class form
a singly linked list through `next`, starting at `gh` in the class's lane (see
[The thread record](#the-thread-record)).
Groups are entries of the heap's `grps` array, not part of the thread record.
A thread that frees a remote slot can therefore reach the owner's group without
the owner's record.

Above these levels, the thread record holds a row and a cell for each class.

The owner moves free slots between the bitmaps and its cell one whole `loc`
word at a time. To refill a cell, it detaches the lowest `loc` word with free
slots. A count-trailing-zeros (`__builtin_ctzll`) of the group's `avail`
selects the span, and one of the span's `mask` selects the word.

### The row

The **row** of a class is a per-thread LIFO stack of pointers to slots that the
thread itself freed (recycled slots). Its storage is in the thread's slot (see
[Threads](#threads)). The thread record holds its bounds `top[c]` and `end[c]`:
the row's entries lie below `top[c]`, and its capacity ends at `end[c]`.

The row serves the most recently freed slot to the next allocation, which no
bitmap search does at the same cost.

The word below each row's base is never written, so it reads NULL. Allocation
pops the word below `top[c]` and treats NULL as an empty row. A free compares
`top[c]` with `end[c]`. Each check is one load, and there is no element count.

A row starts with a capacity of 64 slots (`ROW`), or fewer if 64 slots would
exceed 4 MiB. The row of a class below 1 KiB can grow up to 262144 slots
(`DEEPEST`) or 4 MiB of slots, whichever is fewer. It grows when a free
overflows it and the class has needed a refill since the row last overflowed
(bit c of `dry`). The capacity then doubles instead of evicting slots. A
container that is filled and drained in batches thus ends up with a row that
takes back every slot of a batch, in any order, without a bitmap update, and
serves them again.

The first 64 entries of each class's row are in the class's lane, and the lanes
of all classes follow the thread record in the thread slot. A thread that uses a
few classes touches one or two pages for the record and all of their rows. A row
that grows past 64 entries is copied to a separate area of its own, and moves
back to its lane when it is drained. A row fills from its base upward, so a
thread commits only the pages up to the depth it uses. When a row returns to its
initial capacity, the pages of the rest are released with
`madvise(MADV_DONTNEED)`. The separate areas start on a page and span whole
pages, so the release never reaches the words of another class.

### The cell

The **cell** of a class (`cel[c]`, type `cell`) is the free-slot bitmap of one
`loc` word, detached from its span and held by the owner thread. With the
64-bit bitmap `m`, it stores the address of the word's first slot `p`, the
number of bytes the word covers `len`, the stride, and the stride's reciprocal
`inv`. Allocation takes the lowest set bit. A free of a slot in the cell's word
sets its bit. The span's `used` count includes the cell's slots until the cell
is returned to the span.

## Threads

### Thread slots

When a thread registers with a heap, it claims a **thread slot**: a fixed-size
region (`STACK_BYTES`) of one reservation that lies outside all heaps. The slot
holds the thread record for that heap, a lane for each class, and the areas of
rows that grow (see [The row](#the-row)). The reservation is made once, for
65536 slots, and the count is halved while `mmap` fails. It is advised
`MADV_NOHUGEPAGE`, a class's lane in it is not touched until the class is used,
and it does not count against any heap's size.

A bitmap (`used`) has one bit per slot. A thread claims the lowest clear bit
with compare-and-swap and clears it at exit. Thread creation and exit therefore
never call `mmap` or `munmap`, and the committed memory follows the peak number
of concurrent threads and the classes each of them uses.

The pages of the slot stay committed at exit, and a second bitmap (`left`)
marks the slot. The purge check of any heap (see
[The retention delay](#the-retention-delay)) claims each marked slot that is
still free, releases its pages with `madvise(MADV_DONTNEED)`, and clears both
bits. A thread that registers before the check takes the lowest free slot and
reuses its committed pages. Registration therefore overwrites the whole record,
and a class's first use clears the class's lane up to the NULL word below its
row; the rest of a row needs no zeroed pages.

### The thread record

The **thread record** (`thread`) holds the part of one thread's state in one
heap that the allocation and free paths read: `top` and `end` of every row, the
cells, and the per-thread fields of the remote-free and refill paths. It is at
the start of the thread slot. The rest of a class's state is in the class's
**lane** (`lane`), which follows the record in the slot: the group list (`gh`),
the group that the next word comes from (`gc`), where the class's sweep stopped
(`scan`), the row depth at the last pass (`fill`), the plain span (`plain`),
the last slot that overflowed the row (`sp`), and the first 64 entries of the
row. A class that the thread never uses leaves its lane untouched.

- For the process heap, the record is found through the `_Thread_local`
  pointer `here`. Until the thread registers, `here` points to a shared record
  (`idle`) that is never written: every class's `top` is just past one shared
  NULL word, so the thread's first allocation in a class finds the row empty,
  enters refill, and registers there. A thread's thread-local storage is thus
  one pointer, and a thread that never allocates commits none of the record.
  `malloc` and `free` load the pointer once and address every field relative
  to it.
- For any other heap, the record is found through a `pthread` key, with a
  one-entry thread-local cache.

## Allocation and free paths

### Allocation

1. Pop a slot from the class's row.
2. Otherwise, take the lowest set bit of the class's cell.
3. Otherwise, refill.

### Refill

A refill (`heap_refill`) runs each time the row and the cell of a class are
both empty. It performs these steps in order:

1. Register the thread with the heap, if it is not registered.
2. Post the remote frees the thread has accumulated (see
   [Remote frees](#remote-frees)).
3. Run a pass over one other class (see
   [Reclaiming memory](#reclaiming-a-classs-slots-and-spans)).
4. Collect the remote frees posted to the class.
5. Detach the lowest `loc` word with free slots into the cell. If no span of
   the class has one, adopt abandoned spans of the class (see
   [Thread exit](#thread-exit-and-abandoned-spans)). If there are none, open a
   new span.

### Local free

A free loads the block's tag. If the caller owns the span, the free pushes the
slot onto the class's row. When the row is full:

1. A slot in the cell's word sets its bit in the cell.
2. Any other slot overflows the row, and is handled in one of three ways:
   - If the slot lies within a distance of half the row capacity plus 64 slots
     of the previous overflowing slot, it belongs to a sequential run of frees.
     The cell is returned to its word, and the slot's word is detached as the
     new cell, including the slot. The row is unchanged.
   - Otherwise, if the class has needed a refill since the row last overflowed,
     and the row is below its maximum capacity, the row grows and takes the
     slot.
   - Otherwise, the oldest half of the row is evicted, each slot to its own
     `loc` word, and the new slot is pushed onto the row.

Returning a slot to a `loc` word of a span the thread owns sets the slot's bit.
If the word was zero, it also sets the word's bit in the span's `mask`. If
`mask` was zero, it sets the span's bit in the group's `avail`. The span's
`used` count is then decremented. When `used` reaches zero, the thread sets the
class's bit in its `emptied` mask.

A local free takes no lock and performs no atomic read-modify-write. A free
onto the row writes no span metadata.

## Remote frees

A **remote free** is a free of a slot in a span that another thread owns. Each
span records its owner thread in `owner`. A remote free writes only the
remote-free bitmaps (`ret`, `returned`, `rpend`) or the group's queue. It never
writes the span's `loc` words or its other descriptor fields.

The freeing thread accumulates its remote frees that fall in one `loc` word in
a cell of its own (`out`). It posts that cell when a remote free falls in
another word, at its next refill, on flush, and at exit. Until the cell is
posted, its slots remain counted as in use.

A **post** (`heap_post`) uses one of two mechanisms:

- A **queued post** (`mail_push`) appends one entry to the queue of the owner's
  group: the span's block, the word index and the bitmap. The owner checks the
  queue with two loads per group, `head` and the entry at `head`, at each
  refill and each pass. A batch handed
  from one thread to another thus costs the owner one cache-line transfer to
  wait for, not three.
- A **bitmap post** (`heap_post_ret`) performs up to three atomic fetch-ORs.
  The first sets the bits in the `ret` word. If the `ret` word was zero, the
  second sets the word's bit in the span's `returned`. If `returned` was zero,
  the third sets the span's bit in the group's `rpend`, which the owner checks
  with one load per group. A bitmap post spreads contention over several cache
  lines and never waits.

The queue is a bounded MPSC queue of 8 entries (`MAIL`): many producers, and
the owner as its only consumer. A producer reserves an entry with one
compare-and-swap on `tail` and does not retry. It makes a bitmap post instead
if the queue is full or closed, if the span has no owner, or if the
compare-and-swap fails because another producer advanced `tail`. A thread that
is not registered with the heap, one that only frees, makes a bitmap post for
each slot, because a queue entry per object costs the owner more than three
fetch-ORs.

The owner validates each entry as it consumes it. If the span has meanwhile
moved to another owner or group, the owner forwards the entry as a bitmap post.

The queue is part of the group, in the heap, and not of the owner's record. The
record is in the owner's thread slot, which another thread may take after the
owner exits. A post therefore writes only memory that outlives the owner.

A post loads the span's group (`sid`) before its first fetch-OR. Once the owner
has collected the bits, it may release the span and reopen it. After its last
fetch-OR, a post therefore reads nothing but the group it already loaded.

A remote free never writes into the freed object, so the owner never reads
object memory that another core has written. The freeing thread also does not
keep the slot on its own row (see
[Decisions](decisions.md#threads-and-remote-frees)).

## Thread exit and abandoned spans

At exit, or on `nalloc_heap_detach`, a thread performs these steps:

1. It posts its accumulated remote frees and releases its cached large run.
2. It returns its rows and its cells to their `loc` words.
3. It closes the queue of each of its groups after consuming the queue to its
   end. Closing waits for a producer that has reserved an entry and not yet
   written it. Later producers find the queue closed and make bitmap posts.
4. It releases its empty spans to the block pool.
5. It abandons its other spans onto the abandoned list of their class
   (`orphans[c]`). The list is a lock-free LIFO stack, pushed with
   compare-and-swap, that a consumer takes whole with one atomic exchange.

If the exiting thread releases eight blocks or more, it also purges every free
block of the heap at once, without waiting for the retention delay, unless the
delay is set to never. There is no timer, and no later free may come to run the
purge check after a thread that exits with much idle memory.

A refill whose own spans have no free word adopts abandoned spans. It adopts
only spans of the class it needs, and only until one of them has a free word.
It abandons the rest again for other threads:

- A thread that adopted all of them would hold free slots it does not use,
  while the other threads opened spans of their own. Those spans would
  accumulate across generations of short-lived threads.
- A thread that adopted spans of classes it does not use, or adopted before it
  checked its own spans, would hold those spans, and the remote frees posted to
  them, without ever visiting them.

Remote frees to an abandoned span accumulate until a thread adopts it, or until
the next purge check (see [The retention delay](#the-retention-delay)). The
check (`heap_reap`) takes the abandoned list of every class, applies the remote
frees, releases the spans that they emptied, and abandons the rest again.
Without the check, a span whose last objects other threads free after its owner
has exited would hold its blocks for as long as no thread of its class
refilled. If the check releases eight blocks or more, the purge that follows
decommits every free block without waiting for the delay.

## realloc and multi-slot objects

### Shrinking

A request that fits in the current capacity returns the same pointer. A shrink
can also release memory:

- A large run that shrinks to more than half a block frees its tail blocks to
  the pool and stays in place.
- A large run that shrinks to half a block or less, and an object of a big
  class, move when the new size is below a quarter of the capacity and at least
  1 KiB smaller. The object is copied, up to the new size only, into an
  allocation of the new size, and the old slot or run is freed.
- Every other shrink leaves the object in place. An object of a class below
  1 KiB never moves on a shrink.

### Growing

A growing request tries these steps in order:

1. A large run grows in place when the blocks after it are free. It claims them
   in the pool like any run.
2. An object of a big class grows in place when the slots after it in its span
   are free (see [Multi-slot objects](#multi-slot-objects)).
3. Otherwise, realloc allocates, copies the old capacity and frees the old
   object. When the new size is more than one block, the new allocation is a
   large run, so that its next growth can happen in place.

A buffer that keeps doubling is therefore rarely copied. Passes over the class
of an outgrown slot release its emptied spans.

### Multi-slot objects

An object in a big span can occupy several consecutive slots. This is how it
grows in place.

**Extent word.** The **extent word** of a span is `loc` word 4 of its first
block. Bit k is set when slot k continues the object in slot k - 1. An object
therefore consists of its first slot and the following slots whose extent bits
are set. Its usable size is the number of those slots times the stride. A big
span uses only `loc` word 0 for its free slots, so word 4 has no other use.

**Claiming slots.** Only the owner thread claims slots or writes the extent
word. To grow an object, realloc needs every slot between the end of the object
and the end of the new size. Each must be free, either in the span's `loc`
word 0 or in the owner's cell. If all are, realloc clears them there and sets
their extent bits. The first time this happens in a span, the span's `ext` bit
is set and 64 is added to the tag of each of its blocks.

**Freeing.** With the 64 flag in the tag, every free in the span takes the
separate path (`heap_free_extent`), the owner's frees included. That path reads
the extent word to find the object's slots and frees all of them:

- If the caller owns the span and the object has one slot, the slot is freed
  as in a local free.
- If the caller owns the span and the object has several slots, the free clears
  their extent bits and returns the slots to the cell if the cell holds this
  span's word, and otherwise to the `loc` word. A multi-slot object never goes
  on a row.
- Any other thread posts all of the object's slots to the owner and leaves the
  extent word unmodified. Whichever code applies the remote frees to the span,
  the owner or the purge check, clears the extent bits of the slots it frees.

**Moving.** An object cannot grow in place when a slot it needs is in use or
when the new size would extend past the end of the span. realloc then copies
it. When the caller owns the span, the old slots return to the span's `loc`
word, not to the row, unless they are kept (below). On the row, the slot would
be the next one allocated while the neighbour that blocked its growth is still
in use.

**Kept slots.** If the new size would extend past the end of the span, the old
slots are not freed. They are marked in the span's **kept word**, `loc` word 5,
and stay out of use until the span is empty. If freed, they would become the
next object's slots, which could not grow either, and the same would repeat for
every later object of the class. Kept slots count as in use (`used`), and a
span whose only slots in use are kept ones counts as empty.

## Reclaiming memory

### Reclaiming a class's slots and spans

A **pass** over a class (`heap_tend`) performs three steps:

1. It collects the remote frees posted to the class.
2. It returns the class's cell and row to their `loc` words, with an exception
   described below.
3. It sweeps the class's spans (`heap_sweep`). Sweeping a span applies its
   remote frees, releases the span to the block pool if it is empty, and
   otherwise trims it (see
   [Decommitting free big slots](#decommitting-free-big-slots)).

Released blocks stay committed in the pool, where any class can reuse them,
until the retention delay expires.

Each refill can run a pass over one other class:

- If a class is set in the `emptied` mask, the next refill of another class
  runs a pass over it that sweeps all of its spans.
- Otherwise, every eighth refill (`TICK`) runs a pass over the next class in
  round-robin order that sweeps eight of its spans (`SWEEP`).

An idle class therefore releases its memory, and buffers that grow through the
classes by realloc reuse the blocks of one class in the next. A class in use
keeps the spans that its row and cell hold slots of. The pool, not the span,
retains memory for a class that becomes active again.

A pass leaves the row and the cell unmodified if the row is above its initial
capacity and its depth has changed since the previous pass. Otherwise a class
that is still filling and draining batches would lose its slots at every pass.
If the row's depth has not changed, the pass drains it, and the row returns to
its initial capacity.

### Decommitting free big slots

Spans of big slots, from an 8 KiB stride, decommit the pages of free slots
while the span is live. Such a span has one `loc` word of free bits. `loc`
words 1 to 3 record which slots were free at the last sweep, which were free at
the sweep before, and which have been decommitted. A sweep decommits the pages
of the slots that have been free at three consecutive sweeps, with
`madvise(MADV_DONTNEED)`, and marks them. Allocating a slot clears its mark.
Nothing is written into a free slot, so its decommitted pages can return as
zero-filled pages.

Only spans below `split` are trimmed, because a partial release would split a
huge page. Slots on a row or in a cell are not free in the bitmap, so their
pages stay committed.

### The block pool

The block pool is the heap's bitmap of blocks in use (`bits`), and it is
lock-free:

- A run is claimed one 64-bit word at a time, with a compare-and-swap of its
  bits in each word. If any block of the run is found in use, the words already
  claimed are released.
- A run is freed by clearing its bits with an atomic AND.
- The search is first-fit from a hint (`hint`), the lowest block that may be
  free. Freeing lowers the hint, and allocation from the hint advances it. The
  search scans the requested part first, from that part's own hint, and then
  the whole heap. A run that fits nowhere else can therefore cross `split`.

### The retention delay

Each block records the time it was freed (`freed`). A free block stays
committed for 20 ms (`DELAY`), so that a burst of frees followed by allocations
does not page-fault it back in. When blocks are freed to the pool, the pool
also runs a purge check, at most once per quarter of the delay (5 ms). The
purge decommits every free block older than the delay with
`madvise(MADV_DONTNEED)`. The mapping stays, and only the pages are released.
A block reused later faults its pages back in, one page at a time.

The purge check also releases the pages of the thread slots that threads have
left (see [Thread slots](#thread-slots)).

There is no timer and no background thread. An idle process keeps its
committed memory until it next frees blocks to the pool, except for exiting
threads as described in [Thread exit](#thread-exit-and-abandoned-spans).

`nalloc_heap_retain(ms)` first does what `nalloc_heap_collect` does for the
calling thread. It then sets the delay (`SIZE_MAX` means never) and decommits
the free blocks already older than it. `nalloc_heap_retain(0)` decommits all
free blocks at once.

## Alignment, C++ and fork

### Alignment

Alignments up to 16 bytes need no extra work. For an alignment above 16 bytes
and up to 64 KiB, and a size up to 512 KiB, the size is rounded up to a
multiple of the alignment and served from its class, or from a large run if the
rounded size is above 512 KiB. Every class size at least as large as the
alignment is a multiple of it, and spans start on a block boundary, so the slot
is aligned.

Padded big strides guarantee only 64-byte alignment. A request in a big class
with an alignment above 64 bytes therefore takes the top entry of the class's
row if that slot is aligned. Otherwise it takes a slot from the thread's plain
span of the class (`plain[c]`), whose stride is the unpadded class size. Plain
spans never set their bit in the group's `avail`.

Any other aligned request is served by a large run placed at the alignment.
The alignment can be up to the alignment of `base`, which is 1 GiB in heaps of
1 GiB and more.

### C++

The preload library defines `operator new` and `operator delete` in their
scalar, array and sized forms. They run the same fast paths as `malloc` and
`free`, inlined into each entry point. They bypass libstdc++'s wrappers, which
add a call and their own checks to every `new` and `delete` pair. When `new`
fails, it calls libstdc++'s own operator, which calls the new handler and
throws. The aligned and nothrow forms remain in libstdc++ and call the
preloaded `malloc` and `free`.

### Fork

In the child of a `fork`, only the calling thread exists, so no operation is in
flight. A fork handler reclaims what the other threads held:

- It rebuilds the block bitmap from the existing spans and large runs. This
  frees the blocks that the vanished threads had claimed.
- It abandons their spans, so that the child adopts and reuses them.

The following remain lost in the child:

- the rows and cells of the vanished threads, whose slots count as in use in
  their spans;
- their thread slots, which the handler cannot distinguish from the caller's
  own slots in other heaps;
- the large run each of them cached;
- their groups.

Only the process heap has a fork handler.

## Limits

- **The address space is fixed when the heap is created.** A request that finds
  no free run first releases the calling thread's cached large run, recycled
  slots and empty spans, and then retries. Idle memory held by other threads
  still counts against the size.
- **A heap below 1 MiB is refused,** because each class in use takes at least
  one block. In a small heap, a class whose span would take more than an eighth
  of the heap is served by large runs of one object each instead. In a 1 MiB
  heap, these are the strides above 8 KiB.
- **A large run has fewer than 2^24 blocks** (1 TiB). This matters only in
  larger heaps.
- **`nalloc_heap_destroy` does not count live allocations.** It fails while
  threads are registered, but destroying a heap invalidates every allocation in
  it.
- **Spans take at least 64 KiB of address space.** A process with many threads
  and classes reserves more address space than it touches.
- **`calloc` of a large run zeroes only the blocks written since they were
  first used or last decommitted.** A run whose blocks were freed within the
  delay is zeroed with stores. Decommitting its pages instead would make them
  page-fault in again when the program uses them.
- **A large run costs four atomic read-modify-writes in the pool:** the claim,
  the hint update, the free, and the hint update again. A lock would cost two.
- **The requested size is not recorded.** A growing `realloc` therefore copies
  the whole capacity of the old slot, up to 25% more than the request. Eight
  classes per power of two would copy less, but would raise the resident set
  size with many threads, because each thread would hold partly used spans in
  twice as many classes.
- **Growth in place is limited.** A slot of a class below 1 KiB never grows in
  place. An object of a big class grows only within its span, and only while
  the slots after it are free in the `loc` word or in the owner's cell, not on
  a row. Another thread's object, an object whose next slot is in use, and an
  object that would extend past the end of its span are copied. The copy goes
  into a slot of the class of the new size, or into a large run when the new
  size is more than one block, and the run can then grow in place. The slots of
  an outgrown object that would extend past the end of its span stay out of use
  until the span is empty.
- **Frees that the row cannot hold cost more than a free list.** Such a free
  does bit arithmetic where a free list threaded through the slots would do two
  stores, and a free into the cell does a multiplication and a read-modify-write
  of the bitmap. Containers that fill and drain more objects of one class than
  the deepest row holds, 262144 slots, pay this cost. So do the first rounds of
  a new batch size, while the row grows to fit it.
- **An idle thread keeps its rows and cells.** A thread that stops allocating
  without exiting keeps a row and a cell for each class, counted as in use in
  their spans, until one of its refills runs a pass over that class. A grown
  row whose depth changed since the previous pass stays for one more pass.
- **Each thread slot is about 38 MiB of address space.** If the process's
  address space is limited to less than 64 times that, the thread-slot
  reservation fails and no thread can register.
- **Small spans touch their bitmaps.** A small span that receives remote frees
  touches up to 512 bytes of `ret` words, and one with free slots up to 512
  bytes of `loc` words.
