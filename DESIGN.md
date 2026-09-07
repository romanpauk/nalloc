# Nano allocator proposal

2026-09-07. Proposed architecture, with a range engine and shared page provider.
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

Poll returns on refill and bounded allocation epochs, then return empty spans
to the provider without waiting for a thread to terminate. Keep local and remote
arrays on separate cache lines in the integrated allocator. Packing them
together saves bytes but creates remote writes to the local hot line.
Before acquiring new backing, retire empty spans of other shapes too. Retaining
an empty current span between maintenance points avoids a shared-page CAS on
every malloc/free pair; an idle owner can therefore retain cached span pages.
Budget and measure that cost explicitly. It is not immediate global reuse.

Thread exit release-publishes its remaining spans as abandoned. Another thread
CAS-claims a span before reading mutable geometry or draining returns. Use
non-reused owner identities, or generation-tagged reusable identities. Never
steal local state from a running owner. The exit list, adoption, and descriptor
publication are still unimplemented and require dedicated concurrency tests.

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
Future recyclable child descriptors must also be read only after acquiring a
reference. Child routing metadata is not implemented in this provider yet.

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
formal model-checking proof. Abandoned-span adoption remains unimplemented.
Prepared local
operations are bounded by span capacity; remote RMWs and provider CAS loops
require lock-free 64-bit atomics. OS calls and page faults may block. A stopped
thread can strand its reservations, but no peer may spin on its ownership.

## Metadata, guards, and address lookup

Reserve metadata separately, with PROT_NONE guard pages on both sides. Map its
accessible body lazily, without populating pages. Guards protect region edges;
they do not make writable metadata immune to arbitrary writes. No metadata
ever occupies live or freed user payload. Keep metadata off huge pages.

Use one sparse address directory at root granularity, then a native-page entry
inside the root to locate a child span. Large allocations need a start record;
their interior pages do not need per-object lengths for ordinary free(p).
Small/medium spans need page-to-span routing for their constituent pages.
Reserve directory address space or publish sparse directory leaves once; do
not eagerly initialize a full address-space table. Directory roots and control
records retain stable addresses. Reclaim payload/child metadata, not a control
record that a scanner might still access. Address-width support and the exact
directory layout must be fixed before the first unsized public free API.

Kernel footprint is exactly `32 + 16*ceil(N/64)` bytes, plus `4*N` bytes of
virtual length storage for variable spans. It does not include directory,
owner identity, parent routing, or cache-line/page padding. For a 256-slot fixed
span that is 96 B; for a 512-unit medium span it is 2,208 B, before padding.
Writing sparse starts may still fault an entire length-table page. Report
resident metadata and activation faults, not just bytes written or VA reserved.

The integrated descriptor target is at most 64 B before bitmap/length arrays;
TLS target is at most 256 B (24 small hints, a medium hint, owner/list state).
These are budgets to validate, not measured properties of a complete allocator.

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

Payload reservations and metadata remain mapped until quiescent destroy;
trim discards payload backing only. Each 2-MiB root needs a 64-byte descriptor
plus 64 bitmap bytes, rounded to one resident 4-KiB metadata page on the measured
host. Both metadata and payload have two native guard pages. Root metadata is
initialized when that root is mapped, never for a future arena. New roots are
searched first; there is no recency or resident-page index. A high-water root
list can therefore increase scan cost and metadata RSS. These are explicit
limitations of this stage, not a completed retention policy.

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

The core is range.c/range.h plus pages.c/pages.h, with C tests, Linux VM probes, and small
CMake quality/size targets inspired by Latte/Minimap. Optional Google Benchmark
uses a C++ driver around C workloads; the core and correctness tests stay C.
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

Next implementation gates, in order:

1. Guarded address lookup, span activation/routing, and owner exit/adoption;
   then a measured retention budget on the implemented shared provider.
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
