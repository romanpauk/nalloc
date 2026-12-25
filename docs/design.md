# Design

This page is the reference for nalloc's structure: the exact data structures,
the rules that each operation follows, and their edge cases.
[Architecture](architecture.md) explains why the structure is built this way,
one layer at a time, and the sections below follow the order of its layers.
[Decisions](decisions.md) gives the measured comparisons with the alternatives.

## Source files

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
| `internal.h` | The types and constants that the core files share and the selection of a platform header. |
| `platform/` | Memory, thread, and clock primitives for each operating system, with common POSIX operations in `posix.h`. |
| [`include/nalloc/nalloc.h`](../include/nalloc/nalloc.h) | The public API. |
| `preload.c` | The malloc ABI and the C++ operators of the preload library. |
| `platform/windows-malloc.c` | The malloc entry points for the static MSVC CRT. Its C++ operators use these entry points. |
| `platform/windows-dll.c` | The malloc entry points for modules linking to nalloc with the DLL CRT. They pass CRT allocations back to the CRT. |

## Reservation

A heap (`nalloc_heap`) reserves its address space with one anonymous `mmap`
on POSIX (`MAP_NORESERVE` on Linux) or `VirtualAlloc(MEM_RESERVE)` on
Windows. The reservation holds the metadata arrays,
followed by the data area that starts at `base`. Its size depends on how the
heap is created:

- A sized heap reserves exactly its size, rounded up to a multiple of the block
  size. The size comes from `nalloc_heap_create(size)` or, for the process heap,
  from the `NALLOC_HEAP_SIZE` environment variable. It must be between 1 MiB and
  128 TiB. The heap never allocates beyond its size.
- An unsized heap reserves 256 GiB for the process heap and 16 GiB otherwise.
  If the reservation fails, the heap halves the size and retries, down to 1 GiB.

`base` is aligned to the largest power of two that is at most 1 GiB and at
most the heap size. The data area is divided into 64 KiB blocks (`BLOCK`), and
block i starts at `base + (i << 16)`. The process heap is reserved by its first
allocation, under `pthread_once` or `InitOnceExecuteOnce` on Windows.

Windows commits the header and block bitmap at creation. The block pool
commits the other per-block arrays in batches of 64 before advancing `top`.
It also commits an allocated run that contains a clean block. If the commit
fails, the pool returns the bitmap claim and the request can fail with
`ENOMEM`. Each new group is committed before its number is handed out.
Registration commits the pages of the thread record and lanes. A row commits
more pages as it grows. Committed pages become resident on first access.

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
| `grps` | `grp` per block, plus 4096 | The [groups](#groups), numbered from 1. |

Releasing a span clears the `route` and `tag` entries of its first block and
the span's `loc` words that still have bits set, so that a span opened there
starts from clean words. Fork recovery scans the `route` entries to find the
existing spans. The entries of the other blocks still name the released span,
but no code path reads the entry of a free block.

The `tag` entry of each block of a span is the address of the owner's thread
record, plus the class, plus 64 (`ext`) if the span contains multi-slot objects
or kept slots (see [Multi-slot objects](#multi-slot-objects)). Thread records
are aligned to 128 bytes, so the low seven bits of the address are zero and
hold the class and the 64 flag. An abandoned span's tags hold only the class
and the flag. Only the first block of a large run is tagged, with `LARGE`. A
free subtracts the address of the caller's record from the tag:

- If the difference is below 64, the caller owns the span, and the difference
  is the class.
- Otherwise, if bit 6 (the 64 flag) is set, the free takes the multi-slot path
  (`heap_free_extent`), the owner's frees included.
- Otherwise, the free is remote, or frees a large run. The class is the low six
  bits of the tag.

### Pointer-to-span lookup

The span of a pointer p is `route[(p - base) >> 16]`. Before the lookup, the
unsigned offset `p - base` is compared with the heap size. NULL and pointers
from other allocators fail this check, so `free` ignores them. A free on the
common paths reads the block's `tag` and loads `route` only on its slow paths.

## The block pool

The block pool is the heap's bitmap of blocks in use (`bits`), and it is
lock-free:

- A run is claimed one 64-bit word at a time, with a compare-and-swap of its
  bits in each word. If any block of the run is found in use, the words already
  claimed are released. A claim that extends past the blocks ever used raises
  `top` with a compare-and-swap.
- A run is freed by clearing its bits with an atomic AND, after `freed` is set
  for each of its blocks and then the route of the first is cleared. A child
  forked in between finds the run still in use, or free blocks marked as not
  clean (see [Fork](#fork)).
- The search is first-fit from a hint, the lowest block that may be free.
  `hint[0]` covers the whole heap and `hint[1]` the huge-page part (see
  [Huge-page placement](#huge-page-placement)). Freeing a run lowers `hint[0]`,
  and `hint[1]` for a run in the huge-page part, to its first block. An
  allocation that starts at a hint advances it. The search scans the requested
  part first, from that part's own hint, and then the whole heap from
  `hint[0]`. A run that fits nowhere else can therefore cross `split`. A run
  aligned beyond a block starts only on multiples of its alignment.

## Size classes and spans

### Size classes

A size class is defined by its stride, the distance in bytes from one slot to
the next. The classes are 16 to 128 bytes in steps of 16, then four per power
of two up to 512 KiB (`MAX_FIXED`). This gives 56 classes, adjacent ones at
most 25% apart. The class of a request of n bytes is `class_small[(n + 15) >>
4]` up to 1 KiB, and `class_of(n)`, a bit scan of n - 1 with a few shifts and
additions, up to 512 KiB. A larger request is a [large run](#large-runs).

A span holds slots of one class. Its descriptor is the `span` at `desc[i]`,
where i is its first block. It takes the fewest whole blocks that hold 16
slots and has as many slots as fit in them: a block of slots for strides up to
4 KiB, and from 16 to 31 slots above. Slot k starts `k * stride` bytes after
the first block. A new span has every slot free.

The slot index of a pointer is computed without a division. The pointer's
offset in the span is multiplied by the span's fixed-point reciprocal of the
stride, `inv = ceil(2^48 / stride)`, and the product is shifted right by 48
bits. For offsets within a span, the result is the exact quotient.

### Small and big strides

- **Small strides** are the classes below 1 KiB. Their spans are one block, of
  up to 4096 slots in up to 64 `loc` words.
- **Big strides** are the classes from 1 KiB (`BIG`). A big stride is the class
  size plus one cache line (64 bytes), and big class sizes are multiples of
  1 KiB, so slots one stride apart start in different cache sets. A big span
  has at most 64 slots, so `loc` word 0 and `ret` word 0 hold all of them. The
  span uses other `loc` words of its first block as metadata: words 1 to 3 for
  [decommitting free slots](#decommitting-free-big-slots), word 4 as the extent
  word and word 5 as the kept word (see
  [Multi-slot objects](#multi-slot-objects)).

## Free-slot tracking

A span's free slots are bits in the `loc` words of its first block: slot k is
bit k % 64 of word k / 64. The last word of a span covers fewer than 64 slots
when the slot count is not a multiple of 64. Slots freed by other threads are
bits in the `ret` words of the same block, in the same layout.

The span descriptor (`span`) is 64 bytes, one cache line:

| Field | Contents |
|---|---|
| `mask` | A bit per nonzero `loc` word. |
| `returned` | Atomic. A bit per nonzero `ret` word. |
| `inv` | `ceil(2^48 / stride)`. |
| `used` | The slots not set in the `loc` words: allocated, on the owner's row, in its cell, kept, or freed remotely and not yet collected. |
| `stride`, `slots` | The slot size, and the slot count. |
| `sid` | The span's group number shifted left by 6, plus its position in the group. |
| `blocks`, `cls` | Bit fields: the block count (24 bits) and the class (7 bits). |
| `ext` | Atomic. The multi-slot flag, set only by the owner, apart from the bit fields: other threads read `blocks` and `cls` meanwhile, and the flag for the size of an object they hold. |
| `next` | The link in the abandoned list of its class. |
| `owner` | Atomic. The owner's thread record; NULL while the span is abandoned. |

## The thread record

The thread record (`thread`) is the part of one thread's state in one heap
that the allocation and free paths read. It is at the start of the thread's
[thread slot](#thread-slots), aligned to 128 bytes:

| Field | Contents |
|---|---|
| `heap` | The heap. |
| `top[c]`, `end[c]` | The bounds of class c's [row](#the-row). |
| `cel[c]` | Class c's [cell](#the-cell). |
| `spare` | The cached [large run](#large-runs). |
| `emptied` | A bit per class with a span that has emptied. |
| `dry` | A bit per class that has refilled since its row last grew or was drained. |
| `out`, `ps`, `pwi` | The [gathered remote frees](#gathering): a cell, its span and its word index. |
| `tick`, `slows` | The round-robin class and the refill count of [passes](#passes-over-a-class). |
| `live` | Set while the thread is registered. |

A **lane** (`lane`) per class follows the record in the slot and holds the
class's state that the fast paths do not read:

| Field | Contents |
|---|---|
| `gh` | The first group of the class's list. |
| `gc` | The group that the last detached word came from. |
| `scan` | Where the class's sweep stopped: group number shifted left by 6, plus position. |
| `fill` | The row depth at the last pass. |
| `plain` | The thread's [plain span](#alignment) of a big class. |
| `sp` | The last slot that overflowed the row. |
| `row` | A NULL word, then the first 64 entries of the row. |

A class that the thread never uses leaves its lane untouched. Until a class is
first used, its `end` is NULL and its `top` points just past a NULL word.

- For the process heap, the record is found through the `_Thread_local`
  pointer `here`. Until the thread registers, `here` points to a shared record
  (`idle`) that is never written and is not `live`. Every class's `top` in it
  is just past one shared NULL word, and its `end` is NULL.
- For any other heap, a thread-specific key and a one-entry thread-local cache
  (`last`) locate the record. The key is a pthread key on POSIX and a
  fiber-local storage key on Windows. The Windows callback skips cleanup
  during process shutdown, when other threads can no longer finish posting
  their remote frees.

### The row

The row of class c is a LIFO stack of pointers to slots of the thread's own
spans. Its entries lie below `top[c]`, and its capacity ends at `end[c]`. The
word below each row's base is never written, so it reads NULL and ends the
row.

A row starts with a capacity of 64 slots (`ROW`), or as many as fit in 4 MiB
(`ROWBYTES`) if that is fewer, and at least one. The row of a class below
1 KiB can grow up to 262144 slots (`DEEPEST`) or 4 MiB of slots, whichever is
fewer; the row of a big class does not grow. It grows when a free overflows
it, the free is not part of a sequential run (see [Local free](#local-free)),
and bit c of `dry` is set. The capacity then doubles, up to the maximum. Every
refill of the class sets the bit, and growing or draining the row clears it.

The first 64 entries of each row are in the class's lane. A row that grows
past 64 entries is copied to a separate area of its own, which starts with its
own NULL word. The separate areas follow the lanes from the next page, one of
`DEEPAREA` words per class below 1 KiB, and span whole pages. A row fills from
its base upward, so a thread commits only the pages up to the depth it uses.
When a grown row is drained, it moves back to its lane at its initial
capacity, and the pages of its separate area are released with
`madvise(MADV_DONTNEED)`; the release never reaches the words of another
class.

## Cells and groups

### The cell

The cell of a class (`cel[c]`, type `cell`) is the free-slot bitmap of one
`loc` word, detached from its span and held by the owner thread:

| Field | Contents |
|---|---|
| `m` | A bit per free slot of the word. |
| `p` | The address of the word's first slot; NULL if the class has no cell. |
| `inv`, `stride` | The span's stride reciprocal and stride. |
| `len` | The bytes that the word's slots cover. |

Allocation takes the lowest set bit. A free whose offset d from `p` is below
`len` sets bit `(d * inv) >> 48`. The span's `used` count includes the cell's
slots until the cell is returned to the span. The gathered remote frees, `out`,
use the same type.

### Groups

A group (`grp`) describes up to 64 spans of one class owned by one thread. It
is an entry of the heap's `grps` array, not part of the thread record, so a
thread that frees a remote slot reaches the owner's group without the owner's
record.

| Field | Contents |
|---|---|
| `rpend` | Atomic. A bit per position whose span has posted `ret` words. A group taken again keeps it, since a late poster may set it at any time. |
| `avail` | A bit per position whose span has a `loc` word with free slots. |
| `occ` | A bit per occupied position. |
| `next` | The number of the class's next group, 0 if none. |
| `blk[64]` | The first block of the span at each position. |
| `tail` | Atomic. The queue's write position, with bit 63 (`MAIL_OPEN`) set while the queue is open; the link while the group is free. |
| `head` | Atomic. The queue's read position. |
| `cell[8]` | The queue entries: the span's block and word index (`loc`), and the bits. |

A thread's groups of one class form a list through `next`, starting at the
lane's `gh`. A span joins the first group of the list with a free position, and
a new group is appended when all are full. Its `sid` records the group and
position. Leaving a group clears the span's bits in `occ` and `avail`.

Groups that threads give back are kept on a lock-free LIFO list (`gfree`). Its
head is one 64-bit word: the first group's number in the low half and a count
of changes in the high half, which every push and pop increments. A free
group's queue is closed and empty, so its `tail` holds the link to the next
free group, and the queue reopens at its `head`. When the list is empty, a
group never used is taken by an increment of `gtop`. A heap has one group per
block plus 4096 (`GROUPS`), but no more than 2^26 - 1, the largest number that
fits `sid`; this limits heaps of about 4 TiB and more. A span that finds no
group is not opened or adopted.

### Bitmap hierarchy

Returning slots to a `loc` word of a span the thread owns (`heap_put`) sets
their bits. If the word was zero, it also sets the word's bit in the span's
`mask`. If `mask` was zero, it sets the span's bit in the group's `avail`. The
span's `used` count is then decreased. When `used` reaches zero, the thread
sets the class's bit in its `emptied` mask.

Detaching a word (`heap_word`) starts from the group `gc`, or, if that group's
`avail` is zero, from the first group of the list whose `avail` is nonzero,
which becomes `gc`. A count-trailing-zeros (`__builtin_ctzll`) of `avail`
selects the span, and one of the span's `mask` selects the word. The word is
cleared, its bit in `mask` is cleared, and the span's bit in `avail` is cleared
if `mask` became zero. `used` grows by the word's free slots.

Plain spans (see [Alignment](#alignment)) never set their bit in `avail`.

## Remote frees

A remote free writes only the remote-free bitmaps (`ret`, `returned`, `rpend`)
or the queue of the owner's group. It never writes the span's `loc` words or
its other descriptor fields.

### Gathering

The freeing thread gathers its remote frees that fall in one `loc` word in its
cell `out`, with the span in `ps` and the word index in `pwi`. It posts the
cell when a remote free falls in another word, at its next refill, at a flush
(`nalloc_heap_collect`, a full pool), and at exit. Until the cell is posted,
its slots remain counted as in use. A thread that is not registered with the
heap makes a bitmap post for each slot. A free in a span with multi-slot
objects posts all of the object's slots at once.

### Posting

A post (`heap_post`) uses one of two mechanisms:

- A **queued post** (`mail_push`) appends one entry to the queue of the owner's
  group: the span's block, the word index and the bits.
- A **bitmap post** (`heap_post_ret`) performs up to three atomic fetch-ORs.
  The first sets the bits in the `ret` word. If the `ret` word was zero, the
  second sets the word's bit in the span's `returned`. If `returned` was zero,
  the third sets the span's bit in the group's `rpend`. It writes up to three
  cache lines and never waits.

The queue is a bounded MPSC queue of 8 entries (`MAIL`): many producers, and
the owner as its only consumer. A producer reserves an entry with one
compare-and-swap on `tail`, stores the block and word index, and then the bits
with release order. It makes a bitmap post instead, without retrying, if the
queue is full or closed, if the span has no group or no owner, or if the
compare-and-swap fails. A post loads the span's group from `sid` before its
first fetch-OR (see
[layer 8 of Architecture](architecture.md#8-metadata-that-outlives-every-span)).

### Collecting

The owner collects the remote frees of a class at each refill of the class and
at each pass over it (`heap_remote`). For each group of the class:

1. If the entry at `head` holds bits, it consumes the queue up to the first
   empty entry and advances `head`. An entry whose span's `owner` is the thread
   and whose group is this group is applied. Any other entry belongs to a span
   that has moved, and is forwarded as a bitmap post.
2. If `rpend` is nonzero, it takes `rpend` with an exchange. For each position
   still occupied, it takes the span's `returned` with an exchange, and for
   each word, the `ret` word with an exchange. A word that reads zero is
   skipped.

Applying posted bits clears their extent bits if the span has multi-slot
objects, and returns the slots to the `loc` word as in
[Bitmap hierarchy](#bitmap-hierarchy). A sweep also takes each span's
`returned` bits directly.

## Threads

### Thread slots

When a thread registers with a heap, it claims a thread slot: a fixed-size
region (`STACK_BYTES`, about 38 MiB) of one reservation that lies outside all
heaps. The slot holds the thread record for that heap, a lane for each class,
and the separate areas of rows that grow (see [The row](#the-row)). The
reservation is made once, under `pthread_once`, for 65536 slots, and the count
is halved while `mmap` fails, down to 64. It is advised `MADV_NOHUGEPAGE`, and
it does not count against any heap's size.

A bitmap (`used`) has one bit per slot. A thread claims the lowest clear bit
with compare-and-swap and clears it at exit. At exit, a second bitmap (`left`)
marks the slot first, and its pages stay committed. The purge check of any
heap (see [The retention delay](#the-retention-delay)) claims each marked slot
that is still free, releases its pages with `madvise(MADV_DONTNEED)`, and
clears both bits. A thread that registers before the check takes the lowest
free slot and reuses its committed pages. Registration therefore copies the
whole `idle` record over the old one, and a class's first use clears the
class's lane up to the NULL word below its row; the rest of a row needs no
zeroed pages. Registration also increments the heap's `threads` count, which
`nalloc_heap_destroy` checks.

### Thread exit and abandoned spans

At exit, or on `nalloc_heap_detach`, a thread performs these steps, steps 2
to 6 for one class after another:

1. It posts its gathered remote frees and releases its cached large run.
2. It returns its rows and its cells to their `loc` words.
3. It closes the queue of each of its groups: it exchanges `tail` for zero and
   consumes the queue to its end. Closing waits for a producer that has
   reserved an entry and not yet written it. Later producers find the queue
   closed and make bitmap posts.
4. It takes the posted bits of each of its spans, and releases the empty spans
   to the block pool.
5. It abandons its other spans onto the abandoned list of their class
   (`orphans[c]`): it clears `owner`, rewrites the tags without the record,
   and pushes the span with compare-and-swap. A consumer takes the whole list
   with one atomic exchange.
6. It gives its groups back to `gfree`.
7. It clears `live`, points `here` back at `idle`, decrements `threads`, and
   releases its thread slot.

Before step 7, if the thread has released eight blocks or more, it purges
every free block of the heap at once, without waiting for the retention delay,
unless the delay is set to never.

`nalloc_heap_collect` does steps 1 to 4 without closing the queues, keeps the
spans that are in use and the groups, and then adopts abandoned spans of every
class.

`nalloc_heap_reset` frees the whole heap for the calling thread. It fails with
`EINVAL` for the process heap and with `EBUSY`, changing nothing, while any
other thread is registered; no other thread uses the heap while it runs. It
proceeds in four steps:

1. `heap_flush` does steps 1 to 4 for the caller's record, as
   `nalloc_heap_collect` does, and the record is set to what registration
   leaves. The caller stays registered.
2. `heap_reap` takes in the `ret` words of abandoned spans, and the lists in
   `orphans` are cleared.
3. Every span and run in blocks below `top` is released through `heap_release`,
   as a free releases it: `pool_give` stamps `freed` with the current time,
   clears the bits and lowers `hint`. The blocks wait for the retention delay
   like any free block, and `calloc` of a large run still zeroes the blocks
   whose `freed` is set.
4. `gtop` and `gfree` are cleared, since every queue is empty and the groups
   start again unused.

`top`, `checked`, the delay, the mapping and the key stay. The cost grows with
the blocks below `top`, the classes the caller has touched and the entries on
its rows, and not with the size of the heap. `top` stays at its high-water
mark. Reset adds no check to allocation or free. A request that finds no free
run in the pool for a span or a large run does the same steps without
adopting, and retries once.

A refill whose own spans have no free word adopts abandoned spans
(`heap_adopt`). It takes the class's list whole and adopts its spans one by
one: it sets `owner`, retags the blocks, gives the span a place in a group,
and applies its posted bits. It releases a span that this empties. Once a
span has a free word, a plain span for an aligned request (see
[Alignment](#alignment)) and another span otherwise, it abandons the rest again
for other threads.

Remote frees to an abandoned span accumulate until a thread adopts it, or until
the next purge check. The check (`heap_reap`) takes the abandoned list of every
class, applies the remote frees, releases the spans that they emptied, and
abandons the rest again. Without the check, a span whose last objects other
threads free after its owner has exited would hold its blocks for as long as no
thread of its class refilled. If the check releases eight blocks or more, the
purge that follows decommits every free block without waiting for the delay.

## Reclaiming memory

### Passes over a class

A pass over a class (`heap_tend`) performs three steps:

1. It collects the remote frees posted to the class.
2. It returns the class's cell and row to their `loc` words, unless the row is
   above its initial capacity and its depth has changed since the previous
   pass (`fill`). A drained row returns to its initial capacity.
3. It sweeps the class's spans (`heap_sweep`), from where the last sweep
   stopped. Sweeping a span applies its remote frees, releases the span to the
   block pool if it is empty, and otherwise trims it (see
   [Decommitting free big slots](#decommitting-free-big-slots)).

Each refill can run a pass over one other class:

- If a class is set in the `emptied` mask, the next refill of another class
  clears the bit and runs a pass over it that sweeps all of its spans.
- Otherwise, every eighth refill (`TICK`) runs a pass over the next class in
  round-robin order, if the thread uses it, that sweeps eight of its spans
  (`SWEEP`).

Released blocks stay committed in the pool, where any class can reuse them,
until the retention delay expires. A class in use keeps the spans that its row
and cell hold slots of.

### Decommitting free big slots

Spans of big slots with a stride from two pages, 8 KiB with 4 KiB pages,
decommit the pages of free slots while the span is live. `loc` words 1 to 3 of
the span's first block record which slots were free at the last sweep, which
were free at the sweep before, and which have been decommitted. A sweep
releases the whole pages inside the slots that have been free at three
consecutive sweeps, and marks them; the slots stay usable, and nothing relies
on their contents. Detaching a word, or claiming
slots to grow an object, clears their marks.

Only spans below `split` are trimmed, because a partial release would split a
huge page. Slots on a row or in a cell are not free in the bitmap, so their
pages stay committed.

### The retention delay

Each block records the time it was freed (`freed`, in ms of
`CLOCK_MONOTONIC_COARSE`, `CLOCK_MONOTONIC` on macOS, or `GetTickCount64`
on Windows, never 0). A free block
stays committed for 20 ms (`DELAY`). When blocks are freed to the pool, the pool
also runs a purge check, at most once per quarter of the delay (5 ms); the
thread whose compare-and-swap on `checked` succeeds runs it. The check first
reaps the abandoned spans (see [Thread exit](#thread-exit-and-abandoned-spans)).
The purge then claims each run of free blocks older than the delay in the pool,
decommits it, marks its blocks clean (`freed` 0), and frees it again. A clean
block must read zero, since `calloc` writes only blocks whose `freed` is set.
Linux decommits with `madvise(MADV_DONTNEED)`, which zeroes private anonymous
pages. On macOS and FreeBSD, `madvise` may keep the contents, so a fresh
anonymous mapping (`mmap` with `MAP_FIXED`) replaces the range. The other
decommits, of big slots, deep rows and thread slots, rely on no zeros and use
the same call, since `madvise` there may leave the pages resident. In the
huge-page part, the purge decommits only whole, aligned huge pages (see
[Huge-page placement](#huge-page-placement)). The mapping stays, and a block
reused later faults its pages back in, one page at a time. Last, the check
releases the pages of the thread slots that threads have left (see [Thread
slots](#thread-slots)).

Windows decommits whole free blocks, drained rows and vacated thread slots
with `VirtualFree(MEM_DECOMMIT)`. Recommitted blocks read as zero.
`DiscardVirtualMemory` releases pages inside free slots of a live span while
keeping them accessible. All blocks on Windows are below `split`, so the
purge can release any run of free blocks.

`nalloc_heap_retain(ms)` first does what `nalloc_heap_collect` does for the
calling thread. It then sets the delay (`SIZE_MAX` means never) and decommits
the free blocks already older than it. `nalloc_heap_retain(0)` decommits all
free blocks at once.

### Huge-page placement

Block `split` divides the data area into two parts:

- The blocks below `split` are a sixteenth of the heap, at least 64 MiB and at
  most 4 GiB. They are advised `MADV_NOHUGEPAGE`, as is the metadata.
- The blocks from `split` up are advised `MADV_HUGEPAGE`. Only Linux takes
  the advice; elsewhere the placement and the purge in whole huge pages are
  the same, without it. If fewer than four
  huge pages fit above the small-page part, `split` equals the block count and
  the heap has no huge-page part.

On huge pages, the first touch of a 2 MiB range commits all of it, and
khugepaged collapses a partly released huge page into a full one again. The
pool therefore places a run on huge pages only where its use is dense:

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
blocks that have all been free for the retention delay. The free blocks of a
partly used huge page stay committed and are reused.

## Large runs

A request above 512 KiB is served by a large run: whole blocks from the pool,
with one `route` entry and one descriptor of class `LARGE` at the first block,
and no slots. Freeing it returns it to the pool directly.

Each thread caches one freed large run of up to 8 MiB (`spare`, `CACHED_RUN`
blocks) and reuses it for its next request of the same block count and an
alignment of at most a block. While `spare` is occupied, the other large runs
that the thread frees return to the pool. The cached run is not in the pool, so
no purge decommits it: the thread releases it at exit, at
`nalloc_heap_collect`, `nalloc_heap_retain` and `nalloc_heap_reset`, and when
the pool has no free run.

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

Passes over the class of an outgrown slot release its emptied spans.

### Multi-slot objects

An object in a big span can occupy several consecutive slots. This is how it
grows in place.

**Extent word.** The extent word of a span is `loc` word 4 of its first block.
Bit k is set when slot k continues the object in slot k - 1. An object
therefore consists of its first slot and the following slots whose extent bits
are set. Its usable size is the number of those slots times the stride. A big
span uses only `loc` word 0 for its free slots, so word 4 has no other use.

**Claiming slots.** Only the owner thread claims slots or writes the extent
word. Plain spans take no multi-slot objects. To grow an object, realloc needs
every slot between the end of the object and the end of the new size. Each
must be free, either in the span's `loc` word 0 or in the owner's cell. If all
are, realloc clears them there and sets their extent bits. The first time this
happens in a span, the span's `ext` flag is set and 64 is added to the tag of
each of its blocks.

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
slots are not freed. They are marked in the span's kept word, `loc` word 5,
and stay out of use until the span is empty; the span's `ext` flag and tag flag
are set as for a multi-slot object. If freed, they would become the next
object's slots, which could not grow either, and the same would repeat for
every later object of the class. Kept slots count as in use (`used`), and a
span whose only slots in use are kept ones counts as empty.

## Allocation and free paths

[The common paths](architecture.md#the-common-paths) lists the steps of
allocation and free. This section gives the slow paths in full.

### Refill

A refill (`heap_refill`) runs each time the row and the cell of a class are
both empty. It performs these steps in order:

1. Register the thread with the heap, if it is not registered, and set up the
   class's lane at its first use.
2. Set the class's bit in `dry`, and post the remote frees the thread has
   gathered (see [Gathering](#gathering)).
3. If a span of the class would take more than an eighth of the heap, serve
   the request as a large run (see [Limits](#limits)).
4. Run a pass over one other class (see
   [Passes over a class](#passes-over-a-class)).
5. Collect the remote frees posted to the class.
6. Detach the lowest `loc` word with free slots into the cell. If no span of
   the class has one, collect again and, if the group `gc` has none, sweep up
   to 64 spans of the class. Then adopt abandoned spans of the class (see
   [Thread exit](#thread-exit-and-abandoned-spans)). If no word has free slots
   yet, open a new span.
7. Take the lowest set bit of the cell.

### Local free

A free by the owner pushes the slot onto the class's row. When the row is
full:

1. A slot in the cell's word sets its bit in the cell.
2. Any other slot overflows the row (`heap_spill`), and is handled in one of
   three ways:
   - If the slot lies within a distance of half the row capacity plus 64 slots
     of the previous overflowing slot (`sp`), it belongs to a sequential run of
     frees. The cell is returned to its word, and the slot's word is detached
     as the new cell, including the slot. The row is unchanged.
   - Otherwise, if bit c of `dry` is set and the row is below its maximum
     capacity, the row grows and takes the slot (see [The row](#the-row)).
   - Otherwise, the oldest half of the row is evicted, each slot to its own
     `loc` word, and the new slot is pushed onto the row.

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
span of the class (`plain` in the lane), whose stride is the unpadded class
size. When that span is full, the request sweeps up to 64 spans of the class
and adopts abandoned ones until one is a plain span with free slots, which
becomes the lane's; only if there is none does it open a plain span. Any sweep,
flush or adoption hands the lane such a span when its own has no free slot. In
a heap where a span of the class would take more than an eighth of it (see
[Limits](#limits)), the request takes a one-object large run instead, as a
plain allocation of the class does; runs start on a block, so it is aligned.

Any other aligned request is served by a large run placed at the alignment.
The alignment can be up to the alignment of `base`, which is 1 GiB in heaps of
1 GiB and more.

### C++

The preload library defines `operator new` and `operator delete` in their
scalar, array and sized forms. They run the same fast paths as `malloc` and
`free`, inlined into each entry point. They bypass the C++ library's wrappers,
which add a call and their own checks to every `new` and `delete` pair. When
`new` fails, it calls the library's own operator, which calls the new handler
and throws. The aligned and nothrow forms remain in the C++ library and call
the preloaded `malloc` and `free`.

### Fork

In the child of a `fork`, only the calling thread exists. The others may have
been stopped anywhere, also in the middle of an operation. A fork handler
reclaims what they held:

- It rebuilds the block bitmap from the existing spans and large runs. This
  frees the blocks that the vanished threads had claimed.
- It abandons their spans, so that the child adopts and reuses them.
- It empties the queues of all groups into the `ret` words and lets each open
  queue start again at its `head`. An entry that a producer had reserved and
  not written holds no bits and is passed over; consuming the queue to its end
  would wait for that producer forever.
- It sets the bit in `returned` for each `ret` word that holds bits, and the bit
  in `rpend` for each such span of the caller. A producer sets them only when
  it finds the word or the mask empty, so a word of which nobody was told would
  stay unread, with all that is returned to it later.

The following remain lost in the child:

- the rows and cells of the vanished threads, whose slots count as in use in
  their spans;
- the slots that a vanished thread was moving at the fork and had in neither a
  queue nor a `ret` word nor a `loc` word;
- their thread slots, which the handler cannot distinguish from the caller's
  own slots in other heaps;
- the large run each of them cached;
- their groups.

Only the process heap has a fork handler. The first thread that registers in
it installs the handler once its record is in place, because FreeBSD's
`pthread_atfork` allocates.

## Limits

- **The address space is fixed when the heap is created.** A request that finds
  no free run first releases the calling thread's cached large run, recycled
  slots and empty spans, and then retries. Idle memory held by other threads
  still counts against the size.
- **A heap below 1 MiB is refused,** because each class in use takes at least
  one block. In a small heap, a class whose span would take more than an eighth
  of the heap is served by large runs of one object each instead. In a 1 MiB
  heap, these are the strides above 8 KiB.
- **In a small heap, threads and classes divide the blocks.** Each thread
  keeps a span of its own for each class it uses, and only that thread
  allocates from the span's free slots; a span of a big class is 16 slots and
  can take several blocks. A span of every class takes more blocks than a 1 to
  4 MiB heap has, so such a heap can run out while most of its blocks are free
  slots in other threads' spans. Size a heap for the threads times the classes
  they use.
- **A large run has fewer than 2^24 blocks** (1 TiB). This matters only in
  larger heaps.
- **`nalloc_heap_destroy` does not count live allocations.** It fails while
  threads are registered, but destroying a heap invalidates every allocation in
  it. `nalloc_heap_reset` does the same, and refuses while a thread other than
  the caller is registered.
- **`top` does not fall on a reset.** The blocks below it are released one span
  or run at a time, so the cost of a reset follows the high-water mark of the
  heap, and on a large heap the layout of a later round differs from that of a
  fresh heap.
- **Spans take at least 64 KiB of address space.** A process with many threads
  and classes reserves more address space than it touches.
- **`calloc` of a large run zeroes only the blocks freed to the pool since
  they were first used or last decommitted** (`freed` nonzero); the others are
  zero pages. Such blocks, and the thread's cached run, are zeroed with stores.
  Decommitting their pages instead would make them page-fault in again when
  the program uses them.
- **A large run costs atomic read-modify-writes in the pool:** taking it, a
  compare-and-swap for each bitmap word it covers, one on `top` if it extends
  the blocks ever used, and one on the hint if the search started there; giving
  it back, an atomic AND for each bitmap word, a compare-and-swap on each hint
  it lowers, and one on `checked` at most once a quarter delay. A run within
  one bitmap word costs about four. A lock would cost two.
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
