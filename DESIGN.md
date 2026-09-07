# Nano allocator proposal

2026-09-07. Proposed architecture, with a range engine, shared page provider,
guarded address lookup, span activation, and explicit owner exit/adoption.
There is no malloc replacement yet. Neither universal superiority nor research
novelty is established. The target is a small C allocator that wins useful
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

`take(n, alignment)` finds an aligned free run and marks it occupied. `give(i)`
clears either one bit or the run described by `length[i]`. Adjacent free runs
coalesce implicitly because there are no free-block headers to merge. Fixed
allocation specializes `n=1`; it need not write a length. Use the same mask and
run-search helpers for both. Specialize hot arithmetic, not metadata or policy.

Initial geometry to evaluate on 4-KiB native pages:

| Requests | Span geometry | Rounding |
|---|---|---|
| 1..2,048 B | one native page, fixed class stride | 16-B minimum alignment; four classes per doubling above 128 B |
| 2,049..65,536 B | 64-KiB span, 128-B units | less than 128 B |
| above 65,536 B | variable native-page runs | less than one native page |

Small classes are 16..128 in steps of 16, then 160/192/224/256 and the same
four-per-doubling progression through 2,048: 24 classes. Small objects never
cross a native-page boundary; a page can change class as soon as its objects
are returned. Medium and large both use variable runs, at different strides.
These are initial policies, not three allocation implementations. The two
variable cutovers keep rounding below approximately 6.25% on this page profile.
Tiny requests and fixed classes have different relative rounding costs.

Do not equate "free bytes" with "reassignable pages": a survivor pins its small
page or medium span. A partly occupied medium span can reuse holes for other
variable sizes but cannot yet donate those holes to a fixed-size span. Making
medium spans smaller trades less pinning for more rounding or more spanning
logic. This tradeoff belongs in the first footprint experiment.

## Local and remote operations

Local take/give access local metadata only: no atomic instruction, payload
access, OS call, or allocation. The kernel now keeps one word-index hint in the
descriptor's previously unused four bytes; the descriptor remains 32 bytes.
Every word before the hint is full. Give, including remote drain, rewinds it
when returning an earlier unit. A large or aligned search cannot advance it
past a partial word merely because that request did not fit.

Fixed slots and variable one-unit requests with unit alignment use the same
bit-scan/bit-clear specialization. The available word stays in a register so
claiming its lowest free bit needs no second bitmap load. General runs start
from the same hinted word and retain exact first-fit behavior. Fragmented
searches remain linear in capacity; the hint does not cache a largest-run tree.
The future heap layer will cache one span pointer per class and one medium
pointer; these add no free-object cache beyond the authoritative span maps.

A remote free derives the span and start index, then release-ORs **one start
bit**, even for a run crossing several bitmap words. This RMW is its final
access to that allocation's descriptor. It does not clear occupancy itself.
The owner acquire-exchanges the return word with zero and expands each start
using the same give operation. This is implemented in [range.c](src/range.c).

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
open collects before acquiring new backing. Explicit exit uses the same sweep,
closing empty spans and publishing live ones as abandoned. It snapshots the
next link before closing or publishing a descriptor. The application must call
exit before the record's lifetime ends; a pthread cleanup handler is exercised
by the tests. Automatic TLS registration/destruction is future work.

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
claim, so this ABA needs no generation counter. No thread identity is stored or
reused: ownership is private list membership or one published bit. Never access
another running owner's local state. An unsized local-free policy will still
need to distinguish local and remote returns or post all pointer-only returns.

A stopped publisher or adopter can strand its particular spans, but peers can
claim other published spans or acquire other pages. Adoption scans all roots
and is not constant-time. It is explicit at this stage; even fully returned
abandoned spans retain backing until someone adopts and drains them. The idle
pool does not yet perform automatic maintenance.

## Shared backing without a multiword CAS algorithm

The Linux provider in [pages.c](src/pages.c) uses nominal 2-MiB roots; larger
mappings use the same root descriptor. The quantum is at least 64 native pages
(4 MiB on a 64-KiB page host), and mapping bases are aligned to that quantum or
the requested alignment, whichever is larger. A root has an atomic page-occupancy map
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

Within a root, a four-byte atomic entry per native payload page identifies its
span's first page, plus one; zero means no span. The control prefix contains the
64-byte root descriptor, occupancy/abandonment bitmaps, directory links, and
these routes. It is
rounded to a native-page boundary. Following it, each payload page reserves a
metadata slice of `64 + 2*max(64, native_page/128)` bytes: 192 B on a 4-KiB host,
1,088 B on a 64-KiB host. The slices are cache-line aligned. They stay untouched
until span activation; only the root control prefix is initialized on refill.
All metadata and payload mappings use the same [guarded VM helper](src/vm.c).

[Span activation](src/block.c) claims a payload run, then places its 64-byte
descriptor at the start of the corresponding combined metadata slices. It
clears only actual local and remote bitmap words, places those arrays on
separate cache lines, and reserves an optional length table without clearing
it. Geometry must fit the owned slices. This supports a one-page fixed span
with 16-byte stride and a 16-page variable span with 128-byte stride. It also
supports page-stride spans for large runs through the same code. Alignment
arguments here are in units; public byte alignment and size selection remain
future work. The owner release-publishes routes after initializing geometry.

A remote return takes only the pool and a valid allocation-start pointer. Its
live allocation keeps the page run occupied while lookup acquire-loads the
directory and route and reads the descriptor. Posting its start bit is the
final descriptor access. Close drains returns and refuses a nonempty span;
otherwise it reconstructs the page token, clears routes, and returns the pages.
It never accesses the recycled descriptor afterward. This supports immediate
retyping after the owner observes the last remote RMW, even if that thread has
not yet returned from its call. Lookup does not pin stale pointers or validate
arbitrary frees. Root controls and directory links remain stable until
quiescent destruction; child metadata can be recycled while the pool is live.

Kernel footprint is exactly `32 + 16*ceil(N/64)` bytes, plus `4*N` bytes of
virtual length storage for variable spans. It does not include directory,
owner identity, parent routing, or cache-line/page padding. For a 256-slot fixed
span that is 96 B; for a 512-unit medium span it is 2,208 B, before padding.
Writing sparse starts may still fault an entire length-table page. Report
resident metadata and activation faults, not just bytes written or VA reserved.

The integrated descriptor is 64 B before bitmap/length arrays. A fixed 256-unit
span has two 32-B bitmap arrays on separate cache lines within its 192-B slice;
a variable 512-unit span uses 2,240 B within 3,072 B reserved for its 16 pages.
A nominal 2-MiB root reserves 100 KiB of accessible metadata on the 4-KiB host, plus guards. Only
4 KiB of root control and the shared 4-KiB directory are initially resident;
the first span activates one additional metadata page. Activating every small
span brings root plus directory metadata residency to 104 KiB.

The owner-list link fits the existing 64-byte span descriptor by removing the
stored page offset/count. Offset is recovered from the payload base; page count
is the rounded product of unit capacity and stride. Restricting stride to
16..native_page bytes guarantees less than one page of unused tail, so this
recovers the exact original run, including non-dividing fixed strides. Large
objects use variable page units. Local take/give retain their cached data base.

TLS target remains at most 256 B (24 small hints, a medium hint, owner/list
state). The 16-byte explicit owner record is implemented; TLS and selection
hints are not.

## Retention and huge pages

Returning a span to the common page map must not discard its payload. Prefer
recently used roots with suitable holes before opening cold capacity. Reuse
across size classes and threads then costs only metadata work when the pages
are still resident. "Retained" means not explicitly discarded, not guaranteed
resident: the kernel can reclaim or swap pages independently.

The provider currently retains all returned backing until explicit trim.
`na_pages_trim` claims all free bits in one word with a CAS, discards their
contiguous runs, then release-clears only those claimed bits. Previously live
bits may change concurrently; trim's release mask preserves them. The root
reference excludes reconstruction throughout the OS calls. Advice failure
returns ownership without increasing the successfully advised page count.
Trim includes unused pages in partial roots and never touches a live payload.

While those free payload pages are exclusively claimed, trim also discards
whole native metadata pages wholly contained in their combined slice. It
rounds the slice boundaries inward, never including root controls or a live
span's metadata. No separate metadata occupancy map is needed. Metadata advice
is best effort; the returned count still describes successfully advised payload
pages. Slice fragments at live neighbors or bitmap-word boundaries can retain
metadata pages. Publication of the page bits follows both advice operations.

Payload and metadata reservations remain mapped until quiescent destroy. New
roots are searched first; there is no recency or resident-page index. A
high-water root list increases scan cost and retains control metadata, even
when child metadata is discarded. These are explicit limitations of this
stage, not a completed retention policy.

Next add one explicit retained-byte budget, using measured retained/refault
curves. Trim only pages
exclusively claimed for discard: never publish them free and then call madvise,
which could erase another thread's new allocation. Release ownership after the
OS operation. Include unused pages in partially occupied roots, with the same
claim protocol, so a small survivor cannot pin every previously touched page.
Ordinary page return may decide to discard before publishing when over budget.
Budget charging occurs at page-provider transitions, not every object operation.

Sweep the budget rather than guessing an automatic decay policy. Lower RSS and
fewer refaults cannot both be independently minimized when future demand is
unknown. [MADV_DONTNEED](https://www.man7.org/linux/man-pages/man2/madvise.2.html)
loses anonymous-page contents; later accesses fault zeroed pages back in.
MADV_FREE may retain old bytes and discard them under pressure; neither prompt
RSS reduction nor zero-filled backing can be assumed. Defer it initially.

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

## Code budget and evidence

Keep core C and headers under **1,200 formatted physical lines**, and optimized
core .text under **16 KiB** on the reference build. These are initial ceilings,
not claims that a complete competitive allocator fits yet. Count blank lines
and comments; do not compress formatting. CMake enforces both on every normal
Release build and reports sections including read-only data. Report tests,
experiments, and tooling separately. A new mechanism must fit by removing or
reusing code, or come with a measured argument to change the budget.
On AArch64 compile the kernel with inline atomics so its size does not exclude
outlined atomic helpers or their CPU-dispatch initialization. Compiler/ISA
settings are part of every size result.

The core consists of range, pages, index, block, owner, and VM modules:
**897 formatted physical lines and 6,432 bytes of optimized AArch64 .text**.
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

Next implementation gates, in order:

1. Local span selection and automatic thread cleanup; then a measured retention
   budget on the implemented shared provider.
2. Unsized malloc/free, checked calloc overflow, realloc preservation and copying,
   aligned allocation, errno/zero-size semantics; only then interposition.
3. Verified bindings for glibc, jemalloc, mimalloc, Google TCMalloc and separately
   gperftools; pinned versions/configurations and fresh-process repetitions.
4. Equal-work cold/warm, touched/untouched, phase-change, mixed-lifetime,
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
