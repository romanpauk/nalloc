# Nano allocator proposal

2026-09-08. Implemented range engine, shared page provider, guarded address
lookup, span activation, size selection, automatic thread cleanup and Linux
malloc replacement. Neither universal superiority nor research novelty is
established. The target is a small C allocator that wins useful
workloads on time, resident memory, and faults together.

The central choice is **one range representation, reused at different units**.
A fixed allocation takes one unit whose stride is its size class. A variable
allocation takes several units and records its length at the first unit only.
The distinction is geometry and one optional length store, not two lifecycles.

## What to keep, what to simplify

The old implementation has 57 production C files and 19,391 C source lines,
before headers. It already shares page containers: merely extracting another
helper would repeat that design. Its [recorded comparison](benchmark-results/2026-09-07-allocator-comparison-summary.md)
shows good steady-state results but severe phase-change costs; alternating
medium/small allocation incurred 16,624 minor faults versus glibc's 320. Those
are historical measurements, not results for this new tree. The same report
invalidates its mimalloc samples because interposition did not take effect.

Keep external metadata, local allocation, and remote return bits. Replace the
multiple caches, cursors, manifests, extent classes, metadata transactions, and
retention coordinators with explicit ownership of a much smaller state:

- A **span** describes a contiguous payload range divided into units.
- A **root** is an OS mapping whose pages back spans or a large user allocation.
- A thread owns spans; roots supply pages to every thread through atomic maps.

The proposed difference from the old design is sharing **partly used roots
between threads**, while keeping per-object operations local. Empty small spans
return native pages to that provider at refill/maintenance boundaries. Page retention belongs
to the provider, so changing the allocation kind does not imply discard.

## One representation

For a span with `N` units:

```text
payload:   base + unit_index * stride      no headers, links, or bitmap
metadata:  used[ceil(N/64)]                 owner-only occupancy bits
           returned[ceil(N/64)]             atomic allocation-start bits
           length[N]                       variable only; valid at live starts
           geometry / owner / parent       descriptor, outside payload
```

Zero occupancy means available. Unused length entries are never initialized or
read. Only metadata needed for an activated span is initialized; no payload
walk, free-list construction, full-arena memset, or prefaulting. Initialization
of the few control words that make publication safe is necessary. Zero work at
first allocation is not possible; zero speculative payload work is.

`take(n, alignment, origin)` finds an aligned free run and marks it occupied.
The origin is the span address in units, modulo alignment; a candidate must
satisfy `(origin + first) % alignment == 0`. `give(i)`
clears either one bit or the run described by `length[i]`. Adjacent free runs
coalesce implicitly because there are no free-block headers to merge. Fixed
allocation specializes `n=1`; it need not write a length. Use the same mask and
run-search helpers for both. Specialize hot arithmetic, not metadata or policy.

Implemented initial geometry on 4-KiB native pages:

| Requests | Span geometry | Rounding |
|---|---|---|
| 1..524,288 B | fixed class stride; 1 page to 8 MiB per span (below) | 16-B minimum alignment; four classes per doubling above 128 B, under 25% |
| above 524,288 B | variable native-page runs | less than one native page |

Fixed classes are 16..128 in steps of 16, then 160/192/224/256 and the same
four-per-doubling progression through 524,288: 56 classes. A span holds sixteen
slots, at least one page and, above 2,048 B, at least 128 KiB, but through
32-KiB strides at most 64 pages, the longest run that can share a root. Strides
through 256 B and those leaving one or two slots per page (1,536..2,048 B on
4-KiB pages) keep one page. Strides above a page are allowed while the run ends within
a page of its last slot. Objects in one-page spans never cross a native-page
boundary; a span changes class only after all its objects are returned. Variable
runs remain only for requests above 512 KiB and for alignment above 2,048 B. The [class-range study](measurements/2026-09-21-classes/README.md)
replaced a 64-KiB medium span with 128-B units by these classes: the variable
search costs about two branch mispredictions per operation, making 2..64-KiB
allocation three to eight times slower than a fixed hit.

Do not equate "free bytes" with "reassignable pages": a survivor pins its span.
A partly occupied span cannot donate free slots to another class; larger spans
pin more, but only touched pages are resident. The
[fixed-span geometry study](measurements/2026-09-08-spans/README.md) measured
two- and four-page spans for the small classes: fewer refills, but more pinning
and slower rolling for some. Those classes keep one page; sixteen-slot spans
apply where a page holds few slots and above 2 KiB, where no page geometry
avoids a refill every few allocations.

Empty spans are not returned as soon as they are found empty. Each span records
the owner's epoch when it was last known in use, and only a span unused for 256
span events (promotions and refills) is retired; a class keeps its current fixed
span, variable runs of a whole root or more are retired at once, and collection
or a request above 64 pages flushes them all. Alternating size phases therefore
reuse their spans through the ready queues instead of reopening them; see the
[phase study](measurements/2026-09-21-phases/README.md). An allocation that hits
does no maintenance and keeps no count: the owner's clock advances on span events,
and every eighth also visits one span and shrinks one class's stack of recycled
slots (below). A thread that only hits therefore retires and drains nothing, which
costs nothing because it opens no spans.

## Recycled returns

Every fixed class can keep a small stack of recently returned slots in its owner's
thread record. A local free pushes the slot on the stack without touching the span's
bitmap, and the next allocation of the class pops it, last in first out. A cached
slot still counts as allocated to its span: a span holding one is not empty and is
not retired. A full stack is left alone and the return goes to the bitmap as before,
so a long run of returns pays one comparison. Depth is bounded in bytes: 64 slots
through 2 KiB strides, 16 to 8 to 4 above, and one from 20 KiB, since steady
allocate-and-return traffic needs only the last slot. Remote returns never use it.
Space is lazy: a thread starts with no stacks, the first return of a class that
reaches the bitmap carves the class's stack from a per-thread region of 1,024
slots, and a class that finds the region full never recycles. A thread thus touches
memory only for the classes it returns, and the record with its region is reused,
not remapped, by the next thread to register. Collection, thread exit and opening a
run above 64 pages drain the stacks into the bitmaps, and each eighth span event
halves one class's stack so idle classes release theirs. The pointers occupy at most
8 KiB per thread; the slots they hold pin at most about 4.8 MiB in the worst case,
3.3 MiB of it the single slots of the classes above 20 KiB.

This replaces refilling from spans with one free slot. Without it a rolling workload
packs its live objects into spans with a few free slots in total; a third of
allocations then refill through the ready queue and mispredict, or the allocator
keeps spare spans (an earlier tick did so by accident, using two to three times
jemalloc's memory). See the [recycling study](measurements/2026-09-21-recycle/README.md).

## Local and remote operations

Local take/give access local metadata only: no atomic instruction, payload
access, OS call, or allocation. The 32-B range descriptor uses its eight-byte
hint in three ways. Fixed spans with 1..64 slots store their authoritative free
bitmap directly in hint. Allocation scans and clears one bit; free sets one bit.
No external occupancy word is initialized or accessed for this geometry. Empty
means all valid bits are free; zero means exhausted. There is no duplicate state
to synchronize with a summary. On a 4-KiB host this covers 21 of 24 small classes.
The standalone range API permits a NULL occupancy-map argument for these spans.

Fixed spans with 65..4,096 slots keep the occupancy map exact and cache one
word of it: hint holds that word's free bits and a window index names the word.
Allocation clears the lowest hint bit exactly as in the single-word case and
writes the new word back; it never inspects another word. Zero hint means the
window is exhausted, and the refill path moves it to a word that still has free
slots. A local free or remote collection clears the map bit and, when it lands
in the window, sets the hint bit without a branch; a return to an exhausted
window makes its word current. Initialization marks unused tail bits occupied.
The heap's fixed spans fit these two representations on native pages through
64 KiB. The fixed hit selects between them by capacity, with no per-slot bounds
or length check. Wide spans do not allocate the lowest free slot overall.

The earlier design kept one bit per non-full word instead. Its "word became
full" branch resolved only after a load chain from the summary to the bitmap, so
each of its mispredictions cost a whole dependency chain: 16/32/48-byte rolling
traffic ran 1.2–1.6 times slower than 64-byte traffic. See the
[wide-span study](measurements/2026-09-21-wide/README.md).

All other spans use the external occupancy map immediately after the 128-byte
block descriptor. The range operation receives that map explicitly; it stores
only the returned map, optional lengths, capacity and hint. Variable spans and
standalone fixed spans above 4,096 slots use hint as a word-index prefix: every
preceding word is full, and free rewinds it for an earlier hole. Single-word
aligned fixed requests call the same first-fit search with a temporary occupancy
word derived from hint. They preserve earlier holes and arbitrary address origins.
Fixed and variable bit updates share a primitive receiving the actual word's
address, avoiding array-index arithmetic when that word is already known.

An unaligned variable run claims its first free candidate directly when it fits
within one bitmap word and capacity. Other requests use the common first-fit
search, including runs crossing words; a failed candidate never skips earlier
holes. Only the start length is written. Fragmented variable searches remain
linear in capacity. The heap caches one span pointer per small class and per
variable stride; these add no free-object cache beyond authoritative span state.

A remote free derives the span and start index, then release-ORs **one start
bit**, even for a run crossing several bitmap words. This RMW is its final
access to that allocation's descriptor. It does not clear occupancy itself.
The owner skips zero return words with an advisory relaxed load, then
acquire-exchanges nonzero words with zero. For an inline fixed bitmap, it ORs
the acquired bits into hint and counts them together. Otherwise it expands each
start through the same give operation. A return racing the zero observation
remains occupied and pending for a later collection; this cannot prove an
occupied span empty.
This is implemented in [range.c](src/range.c).

The occupancy map also proves emptiness; there is no separate live-object
counter in either allocation mode. `na_empty` is an owner-only scan that ignores
unused tail bits. Uncollected remote returns remain occupied. Span retirement
collects first and then checks the map; a successful take already proves the
span nonempty. This removes counter writes from allocation and local free, at
the cost of inspecting bitmap words during maintenance and retirement.

The lifetime argument is short: an unpublished remote return still has occupied
bits, so the owner cannot prove the span empty. Once the owner observes the
return, the remote thread has made its final descriptor access. Reusing a start
cannot lose a later return: a subsequent OR is either included in an exchange
or stays pending for the next exchange. Intervening RMWs preserve release
sequences. Geometry can change only after every occupied bit has been returned
and the span has been removed from owner selection. Valid client ownership
transfer is required, as for malloc; duplicate frees are not supported.

The span integration keeps local and remote arrays on separate cache lines.
Packing them together saves bytes but creates remote writes to the local hot
line. The future allocation policy should poll returns on refill and bounded
allocation epochs, then return empty spans to the provider without waiting for
a thread to terminate.
Before acquiring new backing, retire empty spans of other shapes too. Retaining
an empty current span between maintenance points avoids a shared-page CAS on
every malloc/free pair; an idle owner can therefore retain cached span pages.
Budget and measure that cost explicitly. It is not immediate global reuse.

The implemented [owner record](src/owner.h) is a pool pointer and a span-list
head: 16 B, with no separately allocated thread record. Open and adoption attach
spans to this private list. Collect drains returns and closes empty spans;
open attaches new spans without an implicit scan. Explicit exit uses the same sweep,
closing empty spans and publishing live ones as abandoned. It snapshots the
next link before closing or publishing a descriptor. The application must call
exit before the record's lifetime ends; a pthread cleanup handler is exercised
by the tests. The heap layer provides automatic thread registration/destruction.

Each root has a second atomic bitmap, one bit per native payload page, next to
its occupancy map. A set bit marks the first page of an abandoned span. The
former owner release-ORs that bit as its final descriptor access. The span keeps
its existing page claim and reference while abandoned, so trim cannot discard
its payload or metadata. Roots initialize this control map once and retain it
until quiescent destruction. It costs 64 B per nominal root on the 4-KiB host,
within the same already resident control page.

An adopter scans stable root controls and acquire-CAS-clears one set bit before
reading any recyclable descriptor. It then owns the current span, drains its
returns, and attaches it to its own list. A bit can be cleared, recycled, and
published again while a scanner is paused; successful acquire still claims the
current publication. There is no stale descriptor or next-link read before the
claim, so this ABA needs no generation counter. Ownership transfer remains
private list membership or one published bit. The heap additionally publishes
a TLS-address owner identity for local-return dispatch, cleared before abandonment
as described below. No thread reads another running owner's local state.

A stopped publisher or adopter can strand its particular spans, but peers can
claim other published spans or acquire other pages. Adoption scans all roots
and is not constant-time. Heap refill performs adoption; even fully returned abandoned spans retain
backing until someone adopts and drains them. An idle heap has no background
maintenance. Quiescent heap destruction also drains abandoned spans.

## Shared backing without a multiword CAS algorithm

The Linux provider in [pages.c](src/pages.c) uses nominal 2-MiB roots; larger
mappings use the same root descriptor. The quantum is at least 64 native pages
(4 MiB on a 64-KiB page host), and mapping bases are aligned to that quantum or
the requested alignment, whichever is larger. A pool's `growth` sets how many
quanta a new root spans for runs of at most 64 pages (the heap uses eight, 16
MiB); longer runs claim a root exclusively and get exactly their rounded size.
Fewer, larger roots let the heap's one cached routing range cover a typical
working set. A root made for a longer run is dedicated: claims of at most 64
pages skip it, so its spare pages do not spread a thread's small spans over
several roots. A root has an atomic page-occupancy map
and one atomic control word holding a reference count or an exclusive flag.
Reference counts include established spans, large allocations, and in-flight
claims. There is no thread-owned root or separate small/large page pool.

1. Acquire a root reference with CAS unless its exclusive flag is set. A
   candidate in that state is skipped, never waited on.
2. For at most 64 pages, find and CAS-claim a run wholly inside one bitmap word.
   A successful claim retains its reference for the span/allocation lifetime.
   A failed search drops its temporary reference and searches another root.
3. For a larger run, CAS an entirely empty root from zero references to exclusive.
   Reserve the requested run and release-publish the root with one reference.
   Its unused suffix pages immediately become available to smaller claims.
4. On return, snapshot the range, release-clear its page bits, then release the
   reference as the final mutable-state access. Multiword **return** is safe: the held
   reference prevents root reconstruction until all its words are returned.
5. If no suitable root exists, map one lazily and publish it after preparation.
   Mapping failure returns allocation failure; no wait for an owner or purger.

The control word, mapping bounds, geometry, and list links remain stable until
quiescent pool destruction. A release-CAS publishes each fully prepared root;
acquire traversal observes initialization. All head changes during concurrent
use are RMWs, preserving the preceding publishers' release sequences. Concurrent
refills may publish redundant roots; there is no serializing mapping lock.

The reference increment checks saturation and exclusivity. Give release-clears
page bits before release-decrementing the reference. Successful page claims use
acquire CAS, so payload use cannot move before the previous owner's return or
trim's discard. The zero-to-exclusive acquire CAS observes preceding reference
releases; a successful CAS proves the map empty now. Zero-reference ABA is
harmless because no mutable state is read before establishing exclusivity.
Span activation owns its payload page run before initializing the corresponding
child metadata. Pointer lookup instead relies on the existing live allocation
to protect that metadata, as described below.

Short claims pass an atomic word snapshot to `na_find`, the same read-only run
search used by local variable allocation. The one-unit local fast path remains
unchanged. The provider returns a 16-byte sized token (root, first, count), so
it needs no per-page length table. Tokens permit cross-thread return; they are
not sufficient for an unsized public `free(p)`.

This deliberately avoids speculative claims across several atomic words with
rollback, which can livelock. The limitation is real: a >64-page allocation
cannot use a large hole in a partly used root; it needs a fully empty root or a
new mapping. Word boundaries can also reject an otherwise contiguous smaller
run. Measure these losses before adding a helping protocol or buddy tree. The
proposal makes that cost visible rather than hiding it in another backend.

Tests cover mapping/protection/advice/padding-cleanup failures, unpublished
root preparation, a paused referenced search, concurrent last returns, and trim
paused after claiming pages. Simulated exclusive/saturated control words verify
that peers skip those roots. Four allocating threads run alongside trim, with
live payload checks. These tests support the ordering argument; they are not a
formal model-checking proof. Dedicated ownership tests cover competing adoption and publication/reuse races.
Prepared local
operations are bounded by span capacity; remote RMWs and provider CAS loops
require lock-free 64-bit atomics. OS calls and page faults may block. A stopped
thread can strand its reservations, but no peer may spin on its ownership.

## Metadata, guards, and address lookup

Reserve metadata separately, with PROT_NONE guard pages on both sides. Map its
accessible body lazily, without populating pages. Guards protect region edges;
they do not make writable metadata immune to arbitrary writes. No metadata
ever occupies live or freed user payload. Keep metadata off huge pages.

The implemented [directory](src/index.c) uses 512 atomic hash buckets, one
guarded native page on the measured 4-KiB host. The first root lazily creates it;
competing publishers CAS-install one prepared directory and unmap the loser.
There is no directory reservation or initialization at pool setup. Each root
stores one immutable 16-byte link per 2-MiB payload chunk in its control metadata.
Release-CAS publishes links before the root becomes available for allocation.
The hash uses bits above the 2-MiB boundary; lookup compares the full `uintptr_t`
address against each candidate's immutable bounds. It does not truncate to a
48-bit address model or normalize tagged pointers. Collisions can make lookup
linear in the number of roots. Measure this before adding a resize protocol.

Within a root, an eight-byte atomic entry per native payload page points directly
to its span descriptor; NULL means no span. The control prefix contains the
64-byte root descriptor, occupancy/abandonment/warm bitmaps, directory links, and
these routes. It is
rounded to a native-page boundary. Following it, each payload page reserves a
metadata slice of `128 + 2*max(64, native_page/128)` bytes: 256 B on a 4-KiB host,
1,152 B on a 64-KiB host. The slices are cache-line aligned. They stay untouched
until span activation; only the root control prefix is initialized on refill.
All metadata and payload mappings use the same [guarded VM helper](src/vm.c).

The 64-byte root caches its native-page shift and metadata-slice size in three
bytes of existing padding. Both are initialized before directory publication.
One unsigned offset-and-shift operation supplies the page index for bounds
checks and route lookup. Opening or adopting a span uses the cached slice size;
lookup needs only the route load. Native pages from 4 through 64 KiB need shifts
12 through 16 and slices no larger than 1,152 bytes. The geometry cache adds no
mapping, payload touch, or metadata page. Route reads are relaxed atomic loads.
Allocation initializes the descriptor and route before returning the pointer;
a cross-thread client handoff must synchronize that pointer, carrying these
writes to the receiving thread. A live allocation prevents either from being
recycled. Atomic coherence therefore supplies the published route without a
second acquire. Route publication remains release-ordered, and cold directory
traversal still acquires its concurrently published links. This argument does
not permit use of a freed pointer or an unsynchronized client handoff.

Direct pointers replace four-byte page indices. They remove the route's index
adjustment, descriptor-base/slice-size loads and multiplication from free, at a
cost of four metadata bytes per payload page. On a 4-KiB host, a 2-MiB root's
control prefix consequently rounds to 8 KiB instead of 4 KiB. That routing change did not grow span descriptors,
payload geometry, thread records or TLS. No descriptor is cached
across route changes.

[Span activation](src/block.c) claims a payload run, then places its 128-byte
descriptor at the start of the corresponding combined metadata slices. It
clears only actual local and remote bitmap words, keeping the maps adjacent
on separate cache-line boundaries. A short length table fits in the local bitmap's
padding; larger tables follow both maps. This keeps sparse large allocations
from faulting at opposite ends of an untouched length reservation. Length
entries are reserved without clearing them.
Geometry must fit the owned slices. Strides have the form `odd * 2^shift`,
where `odd` is 1, 3, 5 or 7; span creation rejects other strides. All malloc
classes and variable power-of-two strides satisfy this rule. This supports a one-page fixed span
with 16-byte stride and a 16-page variable span with 128-byte stride. It also
supports page-stride spans through the same code, including a one-page variable
span using 136 bytes within its 192-byte slice. Open alignment is in native
pages. Take alignment is in units: fixed indices are relative to the span,
while variable strides must be powers of two and use the actual address origin.
The owner release-publishes routes after initializing geometry.

A remote return takes only the pool and a valid allocation-start pointer. Its
live allocation keeps the page run occupied while lookup acquires directory
links, relaxed-loads the route, and reads the descriptor. Posting its start bit is the
final descriptor access. Close drains returns and refuses a nonempty span;
otherwise it reconstructs the page token, clears routes, and returns the pages.
It never accesses the recycled descriptor afterward. This supports immediate
retyping after the owner observes the last remote RMW, even if that thread has
not yet returned from its call. Lookup does not pin stale pointers or validate
arbitrary frees. Root controls and directory links remain stable until
quiescent destruction; child metadata can be recycled while the pool is live.

Standalone range state for a 1..64-slot fixed span is 40 B: the 32-B descriptor
and one 8-B returned word. Other spans use `32 + 16*ceil(N/64)` bytes, plus `4*N`
bytes of virtual length storage for variable spans. It does not include directory,
owner identity, parent routing, or cache-line/page padding. For a 256-slot fixed
span that is 96 B; for a 512-unit medium span it is 2,208 B, before padding.
Writing sparse starts may still fault an entire length-table page. Report
resident metadata and activation faults, not just bytes written or VA reserved.

The integrated descriptor is 128 B before bitmap/length arrays. Its first cache
line contains range state, payload base, owner identity, class, and prepared
shift/multiplier. The second contains the root, stable lifetime link, owning
thread record, and two reusable-span links. A fixed 256-unit span has two 32-B
bitmap arrays on separate cache lines within its 256-B slice. A variable
512-unit span uses 2,304 B within 4,096 B reserved for its 16 pages.
A nominal 2-MiB root reserves 136 KiB of accessible metadata on the 4-KiB host,
plus guards. The 8-KiB root control prefix and shared 4-KiB directory are initially
resident; the first span activates one additional metadata page. Activating
every small span brings root plus directory metadata residency to 140 KiB.
Unused child slices remain untouched.

The owner-list link is separate from the availability links. Neither a page
offset nor a page count is stored. Offset is recovered from the payload base; page count
is the rounded product of unit capacity and stride. Restricting stride to
16..native_page bytes guarantees less than one page of unused tail, so this
recovers the exact original run, including non-dividing fixed strides. Large
objects use variable page units. Local take/give retain their cached data base.

## Size selection and thread records

The internal [heap API](src/heap.h) provides allocation, calloc, realloc,
aligned allocation, usable capacity, and pointer-only free. Zero allocation
requests receive a minimum slot; unrepresentable page counts fail with ENOMEM
before registration. The caller initializes a stable heap handle before use.
Startup malloc interposition and registration reentry are implemented below;
fork repair remains unfinished.

`na_heap_calloc` checks multiplication overflow before registration and zeros
exactly the requested bytes, including when backing is retained and dirty.
It currently zeros fresh storage too: the warm bitmap tracks potential backing,
not a proof that a particular object is zero. No extra per-object state is added.

`na_heap_usable_size` reads the fixed stride or the length at the variable
allocation's start. A live pointer protects that entry, so queries require no
owner registration or mutation. `na_heap_realloc` keeps the pointer whenever
the new size fits that capacity. Otherwise it allocates, copies the old usable
capacity, and frees only after success. This also works on another thread's
live allocation; ordinary return/adoption handles ownership. Copying capacity
may read padding beyond the old requested size, but never a neighboring object.
Shrinking retains capacity and its backing; adjacent-unit growth and shrink
release are not implemented. Moving an aligned object guarantees 16-byte
alignment, so callers needing stronger alignment must request it again.

The explicit zero-size policy follows Linux malloc behavior: realloc(NULL, 0)
allocates a minimum slot, while realloc(live, 0) frees and returns NULL without
changing errno. Allocation resource failures report ENOMEM; free preserves
errno. These are documented choices for this API, not a claim that zero-size
realloc is portable across C editions. See [Linux malloc semantics](https://man7.org/linux/man-pages/man3/malloc.3.html).

`na_heap_aligned_alloc` accepts any size and a nonzero power-of-two byte
alignment, returning EINVAL for invalid alignment, consistent with the
[Linux aligned-allocation interface](https://man7.org/linux/man-pages/man3/aligned_alloc.3.html).
Requests up to 512 KiB aligned through 2,048 bytes round to an existing fixed
class whose stride is a multiple of alignment. Larger alignment uses page-stride
spans.
The common range search adjusts for each span's address, so an aligned request
can reuse existing gaps without a payload header or an overallocated object.
New spans pass page alignment directly to the existing provider. Alignment
beyond UINT32_MAX native pages fails with ENOMEM; representation checks precede
registration. Ordinary requests and all returns share the same paths.

The [heap](src/heap.c) uses a 56-byte TLS cache: the last explicit heap and record,
the process record, and the last root's immutable base, byte length, route-table
pointer and page shift. The process pointer is installed
before TSD registration can reenter and cleared before the record is released,
including registration failure. Switching explicit heaps preserves it. Active
state is separate guarded metadata. Each 9.4-KiB record (a third of it the lazy region of recycled slots, of which a
thread touches only what it uses) holds an explicit
owner, 26 current-span pointers, 24 reusable-span queue heads, a rotating lifetime
cursor, its parent, and a maintenance counter. One guarded group holds 63 records
and a stable atomic occupancy word; on a 4-KiB host its body reserves 28 KiB.
Only its header
and actually claimed records are initialized. The first group costs one resident
page in the probe; unused record pages remain untouched. A free-only thread
registers nothing. Per-heap pthread keys and libc's own thread-specific storage
are additional platform costs, outside these metadata mappings.

Record claims reuse `na_reserve`, the same acquire-CAS word reservation used by
the page provider. A release-cleared record bit permits reuse only after owner
exit and the last access to that record. Group controls remain stable until
quiescent heap destruction. Racing creators may publish redundant groups, and
old groups retain their high-water resident pages until destruction. No peer
waits for a claimed record. Registration and pthread/VM calls are not covered by
a strict lock-free guarantee for the complete heap API.

A pthread-key destructor clears the TLS cache, closes empty spans, publishes
live ones, and finally releases its record. `na_heap_detach` does this explicitly
for the current thread. Other pthread destructors may allocate again; finite
reentry is tested. The platform limits destructor passes, so endless allocation
from late destructors is not supported. The
[Linux pthread documentation](https://man7.org/linux/man-pages/man3/pthread_key_create.3.html)
describes clearing values before callbacks and the destructor iteration limit.
Destroy requires quiescence and no registered records; EBUSY keeps live
allocations and the heap usable. It drains abandoned returns before unmapping.

Ordinary allocation tries its current span. On fixed exhaustion, a per-class
queue can supply another span in constant time, without scanning the lifetime
list or polling remote returns. A local full-to-nonfull return enqueues an older
span once; the current span stays separate. Queue links are private to its owner.
The circular queue normally selects the oldest span, allowing holes to accumulate
before reuse. One- and two-slot spans select the newest instead, keeping recently
touched bitmap storage in use. The measured all-LIFO policy repeatedly cycled
single holes in larger spans and nearly doubled rolling 80/176-byte time.

For one- and two-slot spans, a newly reusable unqueued span can directly replace
an exhausted current span. It would be selected next by the newest-first queue
policy, so this avoids inserting it only to remove it on the next allocation.
The full previous current remains on the lifetime list. Later frees leave a
nonfull current alone and queue their spans normally. This changes some batched
reuse ordering without adding metadata or deferring bitmap updates.

Unlinking before selection or retirement keeps the availability queues free of
stale descriptors. A known queue head calls the shared unlink primitive directly,
passing the queue address instead of reloading the record and class or checking
membership again. Retirement checks membership before using that same primitive.
Adoption resets the private links and owning record before publishing local
ownership. Remote collection adds newly reusable spans through
the same operation. The independent lifetime list and its cursor remain stable.
Every 256th allocation still runs maintenance even when reusable spans exist.
A countdown makes the hit test a zero check. A newly claimed record starts at
255; each successful hit or supply attempt consumes one, and the boundary
supply resets it to 255 before collection. The first boundary remains allocation
256, including registration reentry. Empty TLS still enters the setup path.
If no reusable span exists, fixed exhaustion passes the known context and
geometry to the shared supply operation. Initialization, variable misses and
maintenance also use that operation; a failed request is retried only if remote
collection recovered an allocation.
Refill rotates through older owned spans, with a visit budget equal to the
requested native-page count. A class with no current span can make one full pass,
which releases empty spans of other shapes. Every 256 allocations also visits
one span. A matching span is reused directly, including when empty; an empty
span of another geometry is closed. Before closing, invalidate its private
hint and unlink it without leaving the cursor in recycled metadata. An owner
that has collected and proved emptiness retires the block directly; retirement
does not collect or scan the occupancy map again. The checked close operation
shares this retirement primitive. Posted returns stay occupied until acquired,
so an empty owner map means no remote return can still change the descriptor.
Refill then tries abandoned spans before opening new backing. A per-pool
atomic count skips this search when no span is abandoned or being published.
Abandon increments before publishing its bitmap bit; successful adoption
acquires that publication and decrements the count. The count never grants
ownership, and a pending publication may cause an otherwise empty scan. It
adds eight bytes per heap and no per-object or per-root state. Ordinary local
hits do not read or update it. Opening a low-level owner span no longer
implicitly scans the owner list; callers request collection explicitly. Cold-class passes, adoption, and provider root searches remain
linear; only fixed selection from a nonempty reusable queue is constant-time.

Free looks up the span and compares its atomic owner identity with the address
of this thread's TLS cache. A match gives locally, including to older spans and
other heaps owned by this same thread; other returns post one bit. Heap open and
adoption set the identity only after claiming ownership. This removes record-token
allocation, group-base bookkeeping, and the record lookup from cached local free.
The root lookup and release operation share the already-computed TLS address.

Slot recovery uses the same shift/multiply operation for local free, remote
post and variable size queries. For an allocation start, `offset = index * stride`.
Remove the stride's power of two, then multiply by the odd factor's inverse
modulo 2^32. The index fits in 32 bits, so the low product recovers it exactly,
even when the byte offset exceeds 4 GiB. Four read-only 32-bit inverses suffice;
the full multiplier and shift are prepared once, before route publication.
Slot recovery reads them directly, with no table lookup, stride decoding or
division fallback. This includes 65,536-byte strides. The local bitmap address is implicit after the descriptor. Close and abandon
use its root pointer directly. The class is cached on ownership acquisition
using the pool's native page size. Variable run counts
and aligned origins reuse the prepared shift.

For a single-word fixed span, local give sets one free bit in the descriptor.
For a larger fixed span, it clears one occupancy bit and sets its word-summary
bit. If the fixed span was full, it also becomes eligible for the reusable
queue; subsequent returns do not change the links. Remote give release-ORs one start bit; the owner consumes it later. These
bitmap operations take constant work. The complete current free is not strictly
O(1): a root-directory collision can require a chain walk, and local variable
give clears every bitmap word covered by the stored allocation length. Posting
only the start bit for variable returns would defer that run clearing to the
owner's next collection rather than eliminate it.

Abandonment clears the identity before publishing the span. Exit releases its
record bit only after closing or abandoning every span, before the TLS address
can be reused by another thread. A recycled record or TLS address therefore
cannot mistake an unadopted span for its own. Identity loads/stores are relaxed
atomics: ownership transfer supplies the ordering, while atomics permit concurrent
remote dispatch during abandonment. Live allocations protect lookup and the
identity read; a remote release post remains the final descriptor access. Remote
threads never inspect another owner's private queue or record.

Fixed spans of every class use whole pages on larger native-page geometries.
Tests simulate these layouts; only the actual 4-KiB host has been measured.
Large spans use native-page units and exactly the page count requested on
opening; compatible holes can be reused.


## Retention and huge pages

Retained backing is preferred because retyping resident pages avoids payload
faults. Retained means not explicitly discarded; the kernel can still reclaim
or swap pages. The budget is potentially resident **free payload capacity**,
not a process RSS cap. Live spans, retained thread-record/control metadata,
libc state, and huge-page backing outside allocated native pages are excluded.

`na_heap_retain(heap, bytes)` collects this thread's empty spans and abandoned
returns, then configures the shared page provider. Configuration requires
quiescent allocator calls; bytes round down to native pages. The default is
retain-all (`SIZE_MAX`), keeping policy choice explicit. `na_heap_collect` can
run concurrently with other allocator operations and does not register a
free-only thread. It preserves live current-span hints and never collects
another active owner's private list. Those owners maintain their own spans;
idle heaps have no background collector.

A third atomic bitmap marks pages allocated since their last successful
payload discard. These pages may be resident even if the allocator cannot tell
whether the application wrote them. The map costs 64 B per nominal 2-MiB root
on this host, inside the already resident control prefix. A root-to-pool pointer
uses the descriptor's last eight padding bytes; the descriptor stays 64 B.
The pool adds a page budget and atomic retained-page count, growing from 32 to
48 B; the heap handle grows from 48 to 64 B. TLS and active record sizes stay
16 and 256 B. Unallocated child metadata and payload remain untouched.

Allocation first tries warm free runs across roots, then falls back to any
available run. `na_reserve` accepts an allowed-bit mask, sharing the same CAS
search for warm runs, unrestricted runs, and thread records. A warm hint can
become stale before the claim; it affects preference only. Once page ownership
is acquired, the allocator marks its actual warm bits and subtracts only the
previously charged bits. Large allocations still require an empty root and
prefer a completely warm requested run before the fallback pass. There is no
LRU or optimal partially-warm large-run selection.

Return reserves as many retained-page credits as fit through a pool CAS. The
kept prefix is charged **before** its page bits become free. Excess pages are
still owned while the shared discard helper advises their payload and whole
metadata pages inside their slices. Successful payload advice clears warm bits;
failed advice leaves them set and charges those pages above budget. Only then
are page bits release-cleared, followed by the final root-reference release.
Acquire claim observes prior credits/discard before accessing payload. The
counter includes credited returns awaiting publication, preventing another
return from spending the same budget. A paused return can hold its own pages
and credits; peers can still claim other backing.

Explicit `na_pages_trim` keeps its force-discard behavior, including never-used
free pages. Budget configuration instead selects only excess warm free bits;
already discarded payload needs no new advice. Both paths reserve selected
bits before discard, temporarily remove their credits, restore credits for
failed advice, and publish only those claimed bits afterward. Previously live
bits can change concurrently; clearing only the claim mask preserves them.
No page scan, shared credit operation, or VM call is added to ordinary span
allocation/return. Accounting is at page-provider transitions, where the
benchmarks measure its synchronization and search overhead.

Discard remains best effort. Budget adjustment retries earlier payload-advice
failures. The shared helper also discards whole native metadata pages wholly
contained within an exclusively owned slice. Individual one-page small spans
have slices too short to reclaim a metadata page; their payload can reach a
zero budget while metadata stays resident. Returning a larger combined span or
explicit force trim reclaims those metadata pages. This avoids another dirty
map or speculative reclamation of neighbors' metadata. Root controls, directory,
thread groups, and mapping reservations remain until quiescent destruction.

[Measured curves](measurements/2026-09-07-retention/README.md) sweep zero through
2 MiB. Lower RSS and fewer refaults cannot both be independently minimized when
future demand is unknown. [MADV_DONTNEED](https://man7.org/linux/man-pages/man2/madvise.2.html)
drops anonymous contents; later access faults zero-filled pages back in.
MADV_FREE defers reclamation and does not guarantee prompt RSS reduction; it
remains deferred. No decay timer, background thread, or adaptive default is
introduced without a workload supporting that extra policy.

The provider supports opt-in THP advice on aligned payload ranges through the
same VM path; failed huge-page advice does not fail allocation. Native mode and
metadata use checked MADV_NOHUGEPAGE advice.
Keep native pages as the initial baseline; do not synchronously collapse or
prefault on malloc. Advising a huge page can increase RSS for sparsely touched
allocations, and system defrag settings can introduce stalls. Allocation density
does not prove touch density. Record actual AnonHugePages and kernel settings;
advice success is not evidence of huge-page backing. These tradeoffs are
documented by the [Linux kernel](https://www.kernel.org/doc/html/latest/admin-guide/mm/transhuge.html).
Explicit hugetlb pools are deferred because their reservation and release
granularity would expand this first implementation.

## Minimal code and evidence

Keep the smallest clear implementation required for the supported functionality.
There is no fixed line or binary-size ceiling. CMake reports formatted physical
lines per module, their change from HEAD when Git is available, compiled sections
including TLS, and separate totals for tests, experiments, and tooling. Count
headers, blanks, and comments; preserve readable formatting.

For each feature, record the source/text growth and explain the behavior it buys.
Check whether the existing range/span/provider mechanisms can express it, remove
superseded paths, and use measured costs to decide whether a specialization is
worth maintaining. Share code when it removes a real second implementation;
avoid generic interfaces or indirection added solely to reduce a line count.
Necessary correctness and functionality can increase size. Compare performance,
resident metadata, faults, and code cost together before choosing the design.
On AArch64 compile the kernel with inline atomics so its size does not exclude
outlined atomic helpers or their CPU-dispatch initialization. Compiler/ISA
settings are part of every size result.

The core consists of range, pages, index, block, owner, heap, and VM modules.
The current size and TLS sections are recorded in the
[routing-cache measurement](measurements/2026-09-08-route-cache/README.md).
CMake quality/size targets were inspired by Latte/Minimap. Native C++20
GoogleTest cases directly inspect C structures using Clang's C atomic extension;
the allocator stays C17. Google Benchmark uses C++17 drivers around C workloads. Neither dependency is needed for a library-only build. See the
[test guide](tests/README.md) for process isolation and sanitizer coverage.
There is no generic policy interface, configuration generator, or duplicated
allocator. The model covers 6,684,672 exhaustive 16-unit searches, boundary/alignment cases,
cross-word runs, and 100,000 remote returns in each of fixed and variable modes.
It exercises one allocating owner and four concurrent freeing threads. A further
20,000 interleaved operations compare a persistent hint against an independent
bitmap oracle while preserving long-lived objects and checking their contents.

The [first measurement](measurements/2026-09-07-kernel.txt) is a 1-MiB mapping
reused across variable and fixed shapes. It verifies zero payload residency
after bookkeeping, then compares retained reuse with discard/refault. The
probe disables THP to isolate native-page behavior. Its fault counts include
metadata and process activity; mincore isolates payload residency. This is
mechanism evidence, not a throughput or comparative RSS benchmark.

[Google Benchmark measurements](measurements/2026-09-07-search/README.md) compare
the original kernel with the hint and one-unit specialization. They include
fixed batches, aligned and variable runs, survivors, fragmented misses, and an
actual remote-return thread. They also record the remaining small-batch cost
and hardware counters; improvements are not comparisons against malloc.

The [provider measurement](measurements/2026-09-07-provider/README.md) records
Google Benchmark page-run cases and actual retained/trim/refault behavior with
a survivor. It reports native and THP backing separately, and checks the effect
of extracting the shared search on the existing span workloads.

The [span integration measurement](measurements/2026-09-07-block/README.md)
records pointer lookup, remote pointer returns, and activation costs, plus
metadata residency through retyping and trim. With one 16-byte survivor pinning
one 4-KiB payload page, explicit trim reduces metadata from 104 KiB to 12 KiB.
Reusing retained backing for variable spans incurs zero faults in that probe;
refilling after trim incurs 511 payload faults and 23 metadata faults.

The [ownership measurement](measurements/2026-09-07-owner/README.md) records
explicit exit/adoption and a real worker handoff. Exit, pointer returns, and
adoption introduce no extra faults after activation in the recorded probe.
After trimming 511 empty fixed spans, retyping their root for one large variable
allocation keeps metadata at 12 KiB instead of reactivating all 104 KiB.

## Process interface and next gates

`libnalloc.so` now implements startup LD_PRELOAD replacement of the malloc
family on Linux/glibc. A single atomic pointer publishes a lazily mapped,
guarded process heap. Initialization contenders prepare empty heaps independently
and destroy the losers; no once-lock, bootstrap allocator, constructor, or
allocation-function lookup is needed. The winner remains alive through late
destructors. Initialized thread state is cached before `pthread_setspecific`,
so glibc's recursive calloc for TSD can use it. Failed registration abandons
any nested live allocations before releasing the record.

The default process state is an exhausted allocation context: the process-heap
pointer and TLS cache start null. The preload wrappers pass a NULL heap selector
to the common core. `malloc` and `calloc` consume the calling thread's cached
process span without reading the shared heap pointer. Empty contexts, exhausted
spans and maintenance boundaries reach the slow path, which resolves or creates
the guarded process heap. The same core initialization serves realloc and
aligned allocation; failure leaves the context ready for retry. Small aligned
requests preserve the NULL selector when returning to the ordinary allocator,
so LTO can specialize the malloc-family allocation hit to its sole process heap.
The AArch64 fixed hit has no stack frame or acquire load.
The fixed hit contains only ordinary loads/stores and arithmetic; the shared
process pointer is read on slow paths. No free-object cache is introduced.

The shared build uses initial-exec TLS and hides all internal symbols. The
wrapper includes POSIX and legacy alignment, usable-size and sized-free entry
points. Other libc clients keep their libc implementations, following
[glibc's replacement guidance](https://sourceware.org/glibc/manual/latest/html_node/Replacing-malloc.html).
It currently retains all backing and disables THP advice. Sanitizer builds
test the explicit core and omit malloc interposition.

Full LTO optimizes the shared library across the existing C source files.
The explicit archive compiles the same sources without LTO, keeping linker
failure-injection wrappers effective in internal tests. Thread registration,
refill and maintenance stay separate calls: inlining their setup into the
allocation function enlarged every fast call's stack frame. Process heap
initialization is also separated from the allocation hit.
The earlier [profile and paired results](measurements/2026-09-07-fastpath/README.md)
record instruction counts, code size, memory stages, and remaining costs.

Small requests first try the current span with constant count/alignment through
the existing block/range operations. A hit avoids refill geometry and cursor
repair. Every 256th allocation still enters the common maintenance path;
proven fixed-span misses enter its shared supply operation with the known
context and geometry. Thread registration still uses the setup path. Tiny and
larger fixed requests inline the same fixed helper. The entry above 128 bytes
stays out of line, keeping logarithmic classification off tiny requests; only
the malloc ABI entry forces inlining. Refill and initialization remain shared.
The [default-entry measurement](measurements/2026-09-08-default-entry/README.md)
records the instruction, timing and code-size tradeoff.

Medium variable allocations also try the current span before calculating backing
geometry or repairing the maintenance cursor. Their unit count is checked
against capacity before narrowing to 32 bits, then passed to the existing
range operation. The descriptor supplies the prepared power-of-two shift. A separate call keeps the variable search's stack frame out
of the fixed hit. Misses and every 256th allocation still enter the common
slow path. There is no additional object cache or reservation.
Large allocations use the existing common path: a speculative hit probe often
fails on their fully occupied current span and repeats work during fallback.

Free and usable-size queries share one root's immutable routing geometry in
TLS. Unsigned pointer-minus-base and a byte-length comparison validate a hit;
the cached shift and route-table pointer then locate its current page route.
Zero byte length makes default TLS miss without accessing the route table.
A lookup caches geometry only when this thread has a registered record in that
heap, preventing quiescent destruction while the tuple can be used. Detach,
failed registration and thread exit clear the byte length before releasing any
record. A free-only lookup must not cache a foreign heap's geometry: that heap
may be destroyed before the thread's next operation. Tests exercise this
lifetime boundary and alternate live roots with different page geometries.
The cache never holds a recyclable span or class: every lookup reads the current
page route before using the descriptor. Containing bounds also identify the
heap. Route and owner reads remain atomic in C but compile to ordinary AArch64
loads; only remote return executes an atomic RMW. Free-only threads use the
ordinary index without registering. Payload retention is unchanged.
The [routing-cache measurement](measurements/2026-09-08-route-cache/README.md)
records the 24 extra TLS bytes, shorter dispatch, and repeated cycle results.
The earlier [paired measurement](measurements/2026-09-07-hits/README.md)
records the isolated changes and their combined effect.

The [fixed-span summary measurement](measurements/2026-09-07-summary/README.md)
compares this next stage against that frozen binary, with identical preload
workloads. The small heap hit uses an explicit fixed-slot contract; variable
allocations, oversized fixed spans, misses, and periodic maintenance still
enter the shared path. The summary trades additional selection work in simple
batches for bounded word selection with interleaved lifetimes. That stage kept
live-count updates unchanged.

The [free-path measurement](measurements/2026-09-07-free/README.md) then isolates
cached-root dispatch from the TLS/index fallback. The cached path tail-calls a
shared release operation; both compile without a stack frame in the measured
LTO build. The fallback preserves errno and does not register free-only threads.
The same release operation keeps the existing local/remote ownership decision
and final-return RMW contract. Removing the redundant live counter from both
fixed and variable blocks shares one emptiness primitive and preserves the
64-B descriptor layout. The study measures outlining alone and the combined
change against the preceding binary, including multithreaded regressions and
noisy cases rather than extrapolating the small single-thread improvement.

The [routing geometry measurement](measurements/2026-09-08-geometry/README.md)
then removes repeated root-geometry arithmetic through the shared helpers above.
The cached free dispatch remains a leaf function and no longer divides by the
native-page size. Pointer-to-slot recovery remains shared by all block shapes;
an experimental conditional power-of-two shift added code without a consistent
benefit across small classes. The comparison includes 80- and 176-byte requests
to expose non-power-of-two stride costs, using one expanded preload driver.

The [ownership and allocation-hit measurement](measurements/2026-09-08-ownership/README.md)
separates owner-local returns, exhausted default startup and medium variable hits.
Fixed and variable dispatch share the active-context check, but variable
dispatch branches away before the fixed hit. Combining both in one entry
caused the measured compiler to speculate larger-class arithmetic on tiny
requests, adding nine instructions per 16-byte pair. The separated layout
restores the short fixed path without introducing an object cache.

Comparisons use one GoogleTest binary and one Google Benchmark binary calling
standard allocation functions. Neither links nalloc; only LD_PRELOAD changes.
The same applies to the process RSS/fault probe. Binding checks reject ignored
preloads, including the installed mimalloc build without malloc exports.
The [first preload measurement](measurements/2026-09-07-preload/README.md)
records installed glibc/jemalloc/gperftools and an upstream mimalloc build with
its standard override enabled. Google TCMalloc is still a separate missing
comparison, not an alias for gperftools.

The [cache and cursor prototypes](measurements/2026-09-08-cursors/README.md)
were rejected: the compact slot cache regresses rolling 80-byte traffic, while
the variable cursor accelerates large reuse at a cost to medium allocation or
resize. These mechanisms are not part of the implemented representation. The
subsequent fixed-span study also keeps the existing geometry after measuring
throughput, pinning and faults together. Its public sparse-survivor probe remains
available to evaluate future cross-size reuse changes.

Next implementation gates:

1. Address the measured inability to reuse separate small roots for a large
   contiguous request; preserve lazy metadata and quantify the code cost.
2. Finish fork repair and configurable preload retention/THP policy. Late
   dlopen replacement is unsupported; use startup LD_PRELOAD. After a fork
   from a multithreaded process, the child must exec before allocating: vanished
   owners and in-flight claims are not repaired yet.
3. Equal-work cold/warm, touched/untouched, phase-change, mixed-lifetime,
   producer/consumer, thread-churn, large-hole and THP cases. Report elapsed and
   CPU time, tail latency, current/peak RSS, live requested bytes, allocator
   capacity, metadata RSS, minor/major faults, and retained/refault curves.

A win must include application-touch costs and comparable retention settings;
a fast bookkeeping loop with untouched payload proves little about a real heap.
Real application workloads follow the synthetic rejection tests.

## Prior art and novelty boundary

[Mimalloc](https://github.com/microsoft/mimalloc) already uses sharded local and
remote free paths; current v3 also separates metadata and improves sharing.
[Snmalloc](https://github.com/microsoft/snmalloc) is built around returning remote
allocations to their owner. [TCMalloc's Temeraire](https://google.github.io/tcmalloc/temeraire.html)
explicitly treats huge-page packing and release as allocator policy.

Those ingredients are established. The hypothesis here is that a common
start-return/range representation, globally reusable pages, and a deliberately
restricted atomic provider can achieve most of the benefit with much less
code. Do not advertise it as a new algorithm or faster/smaller than those
allocators until the implementation and evidence exist.
