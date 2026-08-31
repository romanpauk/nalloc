# Large page-slot runtime

Date: 2026-08-29

Status: production variable-slot container path shared by medium and large
policy routes; former ordinary-chunk medium, fixed-slot large, and direct
one-allocation extent paths removed; bounded FIFO reuse search and returned-
range reuse are active

## Boundary and owner

`nalloc_large_runtime` is a 24-byte read-only composer over fixed geometry, the
lock-free large backing pool, and the VM backend. It does not own request policy
or thread state. `nalloc_large_active` is the sole hot non-small allocation
state and is exactly 24 bytes:

```text
active slab cursor       8 bytes  next page ID + remaining pages
active container ref      4 bytes  biased page ID; zero means exhausted
candidate head ref        4 bytes  owner-only inactive-container chain
candidate tail ref        4 bytes  O(1) FIFO append; zero means empty
live-start count          4 bytes  owner estimate until the next drain
```

The registered thread exclusively mutates this record. A zeroed record is a
valid exhausted epoch, so first use and ordinary exhaustion fail the same
active attempt and enter the same out-of-line transition.

Generated large zones are not allocation size classes. They are a cold,
lock-free source of aligned backing containers. The transition receives a
policy target and asks for `max(request, target)`: 2 MiB by default for a
medium-route exhaustion and 16 MiB for a large-route exhaustion. The request
itself consumes only its exact page-rounded slot range.

The former fixed-slot per-zone TLS table, kind-2 fixed large descriptor
route, and direct `LARGE` lifecycle are not production fallbacks. Their
runtime APIs, dispatch branches, tests, and benchmark were removed together.
The retained large-head/zone/pool mechanisms now describe and claim backing
containers only.

## Payload and shadow layout

Payload containers contain only user bytes. No header, link, bitmap, requested
size, owner pointer, or free-list node is stored in a payload page.

Each live allocation has one eight-byte `SLOT_RANGE` descriptor at its start
page in the dense descriptor shadow. It stores:

```text
kind                       4 bits
page_count - 1            20 bits  1..262144 pages
requested_size - 1        32 bits  1..2^32 bytes
committed/zero flags       2 bits
reserved                   6 bits
```

Interior pages remain `RETAINED`; exact-base lookup therefore rejects
interior pointers without a payload access. Pointer-to-descriptor lookup is
fixed-geometry arithmetic.

A container is divided into at most 512 geometry segments of at most 512
native pages each. Every segment uses the reusable slab shadow planes:

```text
immutable segment head    32 bytes  owner, generation, slot/page count
owner-local returns       64 bytes  512 returned-start bits
shared remote returns     64 bytes  512 atomic returned-start bits
```

Only allocation start pages are returned. An allocation may cross segment boundaries;
its start segment owns its return bit and its start descriptor supplies the
complete length. One owner-only 64-byte container-policy record holds the live
estimate, generation, candidate link, six eight-byte coalesced free ranges,
and a bounded-overflow flag. It lives at a separate local-shadow record that
remote writers cannot select. The cache repurposes existing padding, so the
record and allocator-wide metadata commitment do not grow.

At 4-KiB pages, the segment state is 160 bytes per 2 MiB, about 0.0076%, in
addition to the geometry-wide eight-byte page descriptor cost of about 0.195%.
At the 1-GiB ceiling there are at most 512 segment records, or 80 KiB, plus one
64-byte policy record and the existing large head. Payload decommit cannot
remove any of this metadata.

## Prepare, consume, transition

The mechanism is the same slot-range consumer used by medium allocation:
preparation publishes a bounded `(next_slot, available_slots)` cursor; the
owner repeatedly consumes exact page-slot ranges; insufficient capacity is the
only normal transition signal.

The normal large allocation path is:

```text
load biased active-container ref
derive current page address
if over-aligned, compute skipped whole pages
if any pages would be skipped, transition
compare requested pages with remaining
advance next page and remaining
increment owner-local live estimate
store one SLOT_RANGE start descriptor
reconstruct payload address
return
```

For ordinary page alignment the adjustment is zero. An over-aligned request
hits only when the cursor is already aligned; otherwise the transition caches
the complete old cursor, retains the prefix, and publishes an aligned cursor.
No page is silently skipped. A hit performs no atomic operation, lock, global
mutation, search, VM operation, structural validation, or payload access.
Per-request size classification and the one descriptor store remain necessary
allocation work; already active geometry and ownership are not revalidated.

A same-owner free compares the exact described allocation end with the already
active cursor. If it is the most recent allocation, the owner rewinds the
cursor, restores its exact page count, decrements the owner-local live estimate,
and retires the external start descriptor. This is constant-time stack reuse;
the next allocation consumes already active data without a refill or bitmap
repair. It adds no shared access to allocation and no atomic, lock, OS call, or
payload access to free.

Older local and all remote returns deliberately do not refill holes in the
active cursor. The owner continues consuming already validated tail space until
it no longer fits the next request. The transition then turns returned exact
ranges into another bounded cursor epoch. This preserves the repository-wide
rule that active data is consumed without checking repair state after every
operation.

On exhaustion, the noinline transition:

1. deactivates the current container into its owner-only policy record and
   appends it to the owner reuse queue;
2. removes and inspects at most four inactive containers from the queue head;
3. validates and acquire-reads each candidate's `OWNED` marker once;
4. derives segment records by fixed arithmetic, validates their immutable
   owner/generation/shape, and acquire-drains remote-return state;
5. derives returned start descriptors by fixed arithmetic, validates their
   canonical slot-range shape, preflights each exact range against the complete
   bounded cache, then coalesces it and retires its descriptor; an invalid
   overlap cannot partially mutate the range cache;
6. resets a container to one full free range when its live count reaches zero;
7. best-fit selects one of at most six fitting free ranges, preserves any
   alignment prefix, and installs the aligned suffix as the next active cursor,
   or prepares another backing container; and
8. appends inspected misses to the queue tail so later bounded searches begin
   with older uninspected containers; and
9. consumes the triggering request before publishing the new active epoch.

The marker acquire is the active mapping boundary. Marker publication occurs
only after every governed segment and descriptor metadata page is committed and
initialized, and retirement removes selectable references before those records
can be restored or decommitted. Consequently rollover does not repeat
commitment-tree validation for every segment or returned start. This is not a
second mapping implementation: validated external callers prove the same geometry
locations through the validated metadata boundary, while the marker-active
traversal uses the sole direct arithmetic primitive directly. Corrupt owner,
generation, slot count, bitmap shape, or descriptor state still quarantines the
container.

Returned holes never interrupt active tail consumption. At transition, however,
reusing a best-fit hole is preferable to opening another physical container:
it reduces committed/metadata working-set spread while leaving the subsequent
consume epoch just as simple. The cache coalesces adjacency and retains at most
six ranges. If a seventh disjoint range arrives, it records overflow and keeps
the six largest ranges; an omitted range remains logically retained and is
recovered when the container becomes empty. This is bounded prospective page
density, not complete best-fit extent management.

The candidate scan ceiling remains four. Head and tail references make the
complete owner-local chain a FIFO queue: deactivation and miss requeue are
O(1), and each transition still inspects at most four containers. The tail
record must be linked and terminal before append; this is preflighted before
the current cursor suffix or any queue link is mutated. A sparse container with
no fitting cached range is still drain-only for that request.

## Container preparation transaction

One transaction owns claim, metadata preparation, VM commitment, publication,
and rollback:

1. map the target container size/alignment to a generated zone;
2. atomically claim one complete zone extent;
3. prepare the external large head and every descriptor metadata page;
4. begin the large-head activation generation;
5. validate retained descriptor state;
6. commit only a missing inaccessible payload suffix;
7. optionally advise complete huge-page-aligned interior ranges when the
   caller's cold density policy requests it;
8. mark the full container descriptor range `RETAINED`;
9. prepare and publish every segment head/local/remote record;
10. initialize the owner-only container policy; and
11. release-publish one `OWNED(owner, first_segment, zone)` marker before
    publishing the TLS active range.

VM commit changes accessibility but does not touch payload bytes, so application
first touch continues to determine residency and NUMA placement. Huge-page
advice is opportunistic: inability to advise does not fail allocation and no
huge-page assumption enters pointer arithmetic. The mechanism receives one
cold backing policy: default, prefer huge pages, or avoid huge pages. It does
not embed a density threshold or platform rule.

The current medium policy uses one 2-MiB container geometry throughout. A
fresh owner with no variable container gives its first container best-effort
avoid-huge advice before payload first touch; later medium containers receive
prefer-huge advice. This keeps a lone medium allocation base-page-dense while
creating an explicit sparse VMA boundary before later dense containers are
committed. Large-route containers retain immediate prefer-huge advice. This
adds no state: the existing zero/exhausted active-container reference is the
first-container signal. Reusing a previously advised retained container
preserves its physical preference fact.

Failure before marker publication releases only the claim and state known to
belong to that transaction. An uncertain commit, partial metadata publication,
failed terminal head transition, or failed claim release quarantines the exact
container and keeps it unavailable. The caller's output is unchanged until the
triggering allocation has been published successfully. Decommit is not used as
fallible rollback.

## Free and memory ordering

Same-owner free performs deterministic pointer-to-descriptor routing. An exact
most-recent match rewinds only the owner's active cursor/live count and stores
`RETAINED` to the external start descriptor. Otherwise it performs one ordinary
OR in the owner-local returned-start line; that fallback does not decrement the
live estimate because the later drain owns reconciliation.

Cross-owner free performs one atomic `fetch_or(release)` in the isolated remote
line. It modifies neither the owner's TLS state nor the owner-local return line.
It performs no payload access, lock, OS operation, candidate-list mutation, or
large-pool mutation.

The owner inspects each remote word with a relaxed atomic load. Zero is only an
advisory skip: a racing or not-yet-observed release OR remains authoritative for
the next drain, while the unchanged live estimate prevents false retirement. A
nonzero word is detached with `exchange(0, acquire)`. Atomic modification order
places a racing release OR either in the detached word or in the next drain, so
a valid return cannot be lost. The acquire observes descriptor publication and
pointer-handoff effects sequenced before the release. The container marker's
acquire read separately synchronizes with its release publication and
establishes accessibility of the immutable segment and descriptor records used
by rollover. No sequentially consistent operation is used.

Validated free additionally proves fixed-geometry bounds, exact page base,
canonical slot-range descriptor, large-partition membership, segment generation,
start-slot bounds, and that the selected return bit was previously clear.
Unvalidated free relies on the live-pointer C allocation contract and consumes
the already published route.

## Close, abandonment, and retirement

Before normal close or thread abandonment clears TLS, the live owner deactivates
its current container by appending it to its complete owner-local FIFO reuse
queue. A structural preflight then checks at most
`NALLOC_LARGE_CONTAINER_CHAIN_CAPACITY` links (386,560 at the G16 pool ceiling),
including exact owner/generation markers, linked state, live-count bounds, and
the free-range cache. The owner walks only that chain, acquire-drains each
container, keeps live containers linked, and retires empty containers. This
same path is used at requested maintenance safe points; it never reconstructs a
live owner by scanning the shared extent pool.

An abandoned-owner reaper has no trusted owner-local head, so its separate
recovery resolver scans the bounded large partition once for the immutable
owner token. It clears stale local links, drains each matching `OWNED` marker,
retires empty containers, and reports whether live ranges remain. Only this
abandoned recovery path pays the global pool scan. Across live owners, work is
proportional to the sum of their chain lengths rather than owners multiplied by
shared extent capacity.

An empty container is retired in this order:

1. transition the marker from `OWNED` to `RETIRING`;
2. prove every local/remote return lane empty and remove every segment head;
3. preserve committed/huge-page physical facts in the large head;
4. finish the head as `AVAILABLE`;
5. atomically release the backing extent claim; and
6. clear the owner-only policy record.

No allocator transition waits for or polls a paused owner. A racing remote free
is either observed by the current drain or leaves a bit that prevents a false
empty proof on the next lifecycle pass.

## Mechanism versus policy

Stable mechanisms:

- generated-zone extent claim/release;
- retained-prefix VM preparation;
- slot-range cursor and exact slot-range descriptor;
- bounded owner-local free-range coalescing and cursor publication;
- fixed-geometry segment routing;
- slab local/remote returned-start bitmaps;
- large-head marker publication;
- owner reconciliation and empty retirement.

Replaceable policy:

- per-policy container target (2 MiB medium, 16 MiB large by default);
- candidate scan budget of four;
- free-range selection score and bounded-overflow retention preference;
- empty-container retention versus immediate claim release;
- decommit/discard thresholds;
- huge-page preference threshold;
- NUMA placement;
- large request ceiling.

Changing policy must not add validation, shared mutation, or remote-state reads
to the active consume epoch.

The 2-MiB medium target and exhaustion-conditioned advice are measured policy,
not geometry requirements. An unconditional 2-MiB/THP experiment was very fast
but raised a single touched 128-KiB allocation's RSS from about 1.9 to 3.8 MiB.
A mixed 1-MiB-first/2-MiB-growth geometry raised mixed-touch RSS to about
6.8 MiB and had unstable phase latency. Keeping one 2-MiB geometry while
withholding advice until a transition preserves sparse RSS and still reduces
the small-to-medium phase's minor faults from roughly 16,500 to 681.

## Evidence and remaining gates

Focused GoogleTests cover compact layout, mixed exact slot counts in one
container, cross-segment allocations, over-alignment, exact-base and duplicate-return
rejection, protected-payload remote return, exhaustion-triggered drain/reuse,
non-LIFO hole reuse, adjacent coalescing, best-fit selection, bounded overflow,
corrupt-cache rejection, failure-atomic overlap preflight, owner reconciliation,
thread abandonment/reaping, and cold statistics. Sixty-four deterministic
randomized 256-page scenarios compare selection with an independent
bounded-range model.

The production large-runtime source was reduced from 1,800 to 928 lines when
the fixed-slot/direct implementation was removed. This is structural evidence,
not a binary-size result. That consolidation checkpoint's GCC Release evidence
records 97,084 DSO
`.text` bytes, 480 TLS bytes, a 660-byte public `malloc` body, and a call-free
ordinary-alignment large hit. Clang records 106,844 DSO `.text` bytes and a
476-byte `malloc`. The compile-time native-page specialization
removed 72 bytes from `malloc` without changing the dynamic aligned path. The
retired fixed-head/descriptor/router slice had no production caller after this
consolidation; deleting it removed another 992 DSO `.text` bytes while
preserving the small allocator's fixed bitmap consume/return adapter. Focused
ASan/UBSan and TSan, dependency-free GCC, MinGW x64, clang-format, and
dependency-aware clang-tidy gates passed at that checkpoint. Commands,
environment, raw footprint, assembly observations, and limitations are in
[`2026-08-27-variable-large-consolidation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-27-variable-large-consolidation-wsl2-aarch64.txt).
The subsequent owner-LIFO checkpoint adds no metadata, leaves the 660-byte GCC
and 476-byte Clang `malloc` bodies unchanged, and grows DSO `.text` by 64/96
bytes to 97,148/106,940 bytes. In short pinned batch-one runs, its 1-MiB+1
median is 10.58 ns/pair and its 2-MiB median is 10.50 ns/pair, versus
216.08/160.00 ns before rewind in the initial single diagnostic. These narrow
results establish the mechanism cost, not allocator-wide performance. Raw
commands, repetitions, and limitations are in
[`2026-08-28-large-lifo-rewind-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-large-lifo-rewind-wsl2-aarch64.txt).
The active-mapping rollover checkpoint then replaces per-segment and
per-return commitment-tree traversal with one marker acquire plus arithmetic
mapping. An exact same-build A/B for a batch-16 rollover workload reduces
retired instructions by 60.3% and branches by 68.3%; elapsed time improved by
roughly 40% in the paired samples but remained host-frequency-sensitive.
It adds no metadata, leaves GCC/Clang `malloc`, `free`, and TLS sizes unchanged,
and changes DSO `.text` by +96/+128 bytes. Raw counters, commands, environment,
and limitations are in
[`2026-08-28-large-rollover-mapping-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-large-rollover-mapping-wsl2-aarch64.txt).
The next slab drain checkpoint writes detached words directly into caller
storage, removes redundant drain popcounts, performs shape validation once, and
skips acquire exchange for an advisory-zero remote word. Relative to the
active-mapping checkpoint, the exact workload retires 30.3% fewer instructions
and 28.8% fewer branches; the integrated batch-16 median falls from 1,060 to 635
ns. It adds no metadata or DSO `.text` and leaves public hot bodies unchanged.
Raw intermediate/final counters, remote-heavy measurements, assembly, and
limitations are in
[`2026-08-28-unit-slab-drain-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-unit-slab-drain-wsl2-aarch64.txt).

The bounded returned-range checkpoint repurposes the existing 64-byte policy
record for six compact ranges and therefore adds zero TLS, `.bss`, `.tbss`, or
metadata bytes. Relative to the immediately preceding 91,676-byte artifact,
GCC Release `.text` is 92,636 bytes (+960); public `malloc` and `free` remain
468 and 164 bytes. In the exact final five-repetition mixed-lifetime run
diagnostic, the nalloc median is 241.766 ns/pair versus jemalloc's 375.845. Its
median pre-timed RSS delta falls from the earlier 9,484 KiB to 5,468 KiB for
3,968 KiB live (-42.3%); jemalloc records 4,500 KiB in the new session. These
battery-powered WSL2 AArch64 measurements establish that returned ranges reduce
the identified spread, not a general allocator ranking. Raw commands,
environment, samples, and allocator discovery are in
[`2026-08-29-returned-range-failure-atomic-final-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-returned-range-failure-atomic-final-wsl2-aarch64.txt).
The focused transition benchmark, compiler, footprint, and limitations are in
[`2026-08-29-returned-range-transition-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-returned-range-transition-wsl2-aarch64.txt).

## FIFO reuse queue checkpoint

A 512-object FIFO batch of 128-KiB requests exposed a weakness that the earlier
bounded-prefix rotation test did not cover. Containers consumed in the current
round repeatedly re-entered the four-entry scan window, while older completely
returned containers remained behind them. Sixteen warmup rounds therefore grew
the payload working set to about 904 MiB instead of reusing about 64 MiB.

The owner record now stores both head and tail references. Deactivation and
inspected misses append at the tail; inspection removes from the head. All
operations remain owner-only and O(1) outside the existing four-container
inspection. A tail append first proves that head/tail emptiness agrees and that
the recorded tail is linked and terminal. Current cursor and free-range state
remain unchanged if that preflight fails.

The tail grows `nalloc_large_active` from 20 to 24 bytes, but consumes existing
alignment padding in `nalloc_thread`; the production thread remains 448 bytes
and preload TLS remains 472 bytes. GCC/Clang Release DSO aggregate text grows by
224/200 bytes to 103,410/113,692 bytes. Public `malloc` and `free` remain
456/212 bytes with GCC and 396/236 bytes with Clang. AArch64 inspection confirms
that the inline variable allocation hit does not load the queue head or tail and
has no new branch.

The direct five-repetition 128-KiB FIFO median is 14.619 ns/pair for nalloc,
115.778 for jemalloc, and about 1.63 us for system/mimalloc, with zero nalloc
timed faults. The reverse phase's nalloc pre-timed RSS falls from 903,800 to
69,880 KiB. Raw allocator samples are in
[`2026-08-31-medium-128k-fifo-queue-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-medium-128k-fifo-queue-comparison-wsl2-aarch64.txt)
and
[`2026-08-31-portable-variable-fifo-queue-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-portable-variable-fifo-queue-wsl2-aarch64.txt).
Final correctness, portability, assembly, and footprint gates for this queue
change are recorded in
[`2026-08-31-variable-fifo-queue-acceptance-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-variable-fifo-queue-acceptance-wsl2-aarch64.txt).

## Exact empty-extent reclamation

Empty retirement still separates logical return from physical reclamation: it
release-returns the extent bit while preserving the committed prefix in the
external head and `RETAINED` descriptors. The implemented
`nalloc_large_reclaim_extent` transaction later accepts one chunk-aligned
anchor, a hard page cap, and distinct reclaimed-page output selected by policy,
and performs:

1. deterministic partition routing to zone, group, and extent;
2. one O(1) exact acquire claim of the authoritative extent bit;
3. acquire-claim of a nonempty `AVAILABLE` head as `INITIALIZING`;
4. one complete validation of the `RETAINED` prefix and `UNUSED` suffix;
5. one contiguous payload decommit of the physical prefix;
6. one descriptor publication pass to `UNUSED` and release-publication of a
   zero physical prefix; and
7. release-return of the authoritative extent bit.

The exact pool claim prevents activation from selecting the extent while VM or
descriptor work is in flight. Acquire on that claim observes the retirement
writes preceding the earlier release. The head acquire-release transition owns
its non-atomic physical fields. Descriptor and zero-prefix writes are sequenced
before the final head/pool release publications, so a later acquire claimant
observes complete fresh state. Summary-bit repair remains advisory and relaxed.
No operation waits for a paused thread.

The transaction handles one generated extent, 64 through 262,144 pages. After
exact claim, a zero physical prefix or one larger than the hard cap is returned
without a head transition or VM operation. Success alone writes the exact
reclaimed-page output. It is
O(extent pages), performs two bounded descriptor passes and one VM call, and
adds no persistent metadata. It never reads or writes payload bytes. The normal
allocation, local-free, and remote-free paths are unchanged; there is no poll,
counter, OS call, or new branch in those paths.

All geometry/address products are checked before VM work. Descriptor validation
precedes the fallible call. A failed or uncertain decommit publishes every
extent descriptor and the head `QUARANTINED` and deliberately keeps the pool
bit claimed. Successful decommit publishes `UNUSED` only while the exact
claim/head transition still excludes another writer. Metadata remains mapped
and is sufficient to diagnose or release the quarantined reservation even
though payload is inaccessible.

Focused tests cover exact claims, concurrent exact-claim uniqueness, hard-cap
no-op with unchanged output, zero-prefix no-op, descriptor finish/abort,
protected-payload success, and injected failure at the sole VM step. Current
optimized median CPU times for 256-KiB, 1-MiB, and 16-MiB extents are roughly
0.970/0.999, 1.058/1.069, and 2.545/2.443 microseconds with GCC/Clang. These
include real decommit but exclude later refaults and do not choose a policy.
The five changed mechanism objects grow by 1,516 bytes with GCC and 1,612 bytes
with Clang including unwind data; no metadata/TLS/BSS is added. Public
malloc/free symbol sizes are unchanged. Raw commands and accounting are in
[`2026-08-30-large-extent-reclamation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-large-extent-reclamation-wsl2-aarch64.txt).

The bounded shared policy now excludes zones larger than its page goal, scans
the eligible extent ring in descending size order, skips races without waiting,
and invokes this exact mechanism under page/scan/call limits. Its cursor,
measurements, and composition are documented in
[large-retention.md](large-retention.md) and
[node-reclamation.md](node-reclamation.md). Process invocation, automatic
defaults, and pressure signals remain separate.

## Variable-to-small handoff checkpoint

The allocation policy composes the FIFO drain, retirement, and exact decommit
mechanisms into one portable pass before a failed small consume prepares more
payload. One invocation inspects at most four owner entries, drains at most
4,096 pages, issues at most four exact decommits, and preserves one reusable
container. Live and over-budget entries append to the FIFO tail. The preserved
entry prefers a container without successful huge-page preference; queue order
alone is insufficient because variable allocation searches rotate entries.

No metadata layout, TLS, BSS, local free, remote free, or repeated allocation
path changes. The registered owner is the only queue/policy writer, and the
existing acquire drain consumes remote release returns. Advice failure is
best-effort and allocation remains valid. The focused real-decommit benchmark
for two empty 2-MiB containers has a 1.325-us GCC Release median. Relative to
the preceding portable-density checkpoint, GCC/Clang ELF `.text` grows by
1,536/1,696 bytes to 83,756/90,380 bytes. Public `malloc`, `free`, and shared
slow-dispatch symbol sizes remain unchanged.

Development, ASan/UBSan, focused TSan, clang-tidy/format, dependency-free GCC,
and MinGW x64 gates pass. Raw commands, exact footprint, assembly observations,
and limitations are in
[`2026-08-31-variable-small-handoff-acceptance-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-variable-small-handoff-acceptance-wsl2-aarch64.txt).
