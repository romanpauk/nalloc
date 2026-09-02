# Prepared fixed-stride span groups

Status: archived fixed-stride experiment; production source removed after it
was superseded by the shared slab mechanism, 2026-08-26

The names and layouts below record the experiment as measured; they are not a
second supported allocator mechanism. The raw benchmark records remain under
`benchmark-results/`, while the former headers, sources, tests, and benchmark
target were removed to prevent the fixed-stride prototype from growing in
parallel with `slab`.

## Why the baseline lifecycle is not the repeated path

The baseline medium and large adapters deliberately prove complete allocation
transactions. A retained medium reuse still reserves an arbitrary page run,
resolves and validates its head, republishes its descriptor span, and reverses
those operations on free. A retained large reuse still maps a extent class, atomically
claims a global extent, validates its head and descriptor range, publishes a
new generation, retires that complete range, and atomically releases the
extent. Those are correct transition mechanisms, but they are not suitable as
the repeated `malloc`/`free` consumer.

Pinned Release measurements exposed the distinction. The prepared small hit
beats the measured alternatives at every C40 batch-1 boundary, while the
baseline 32,769-byte medium pair used about 1.87 billion cycles versus about
99 million for the system allocator over identical `perf` work. At 8 MiB the
baseline large pair used about 25.36 billion versus about 93 million. These
exploratory counters include the common warmup and are a design signal; the
accepted implementation requires a complete raw comparison record.

A thread-local list of freed run addresses is not the solution. If the shared
head continues to mean user-live while TLS means locally free, remote free,
thread exit, statistics, reclamation, and ownership recovery observe different
allocation truth. The allocator instead needs a real externally described
container lifetime, just as a slab descriptor remains published while its
external bitmaps track individual object lifetimes.

## Change contract

Mechanism and policy owner:

- `nalloc_prepared_span_group` is an allocation-free, policy-neutral mechanism
  for one externally described fixed-stride group of at most 64 slots.
- Medium policy prepares the first exact `(requested_size, page_count)` shape
  used by a registered thread inside one ordinary 512-page chunk. All
  supported medium alignments normalize to the native page alignment.
- Large policy chooses a generated extent class and claims a bounded contiguous slot
  segment from one existing extent class group.
- Baseline arbitrary medium runs and individual large-extent transactions
  remain transition/fallback mechanisms. Promotion, active-group count,
  capacity, density, retention, and decommit thresholds remain policy.

Mutation and cache-line ownership:

- The group header and dense payload-page route are immutable while published.
- One owner thread exclusively mutates the local availability bitmap and its
  compact active-group reference.
- Remote writers modify only an isolated atomic remote-return bitmap with one
  release OR. They never modify the owner's local line.
- Global page or extent availability is changed only while preparing or
  retiring the complete group, not per user allocation.

Input dimensions and production ceilings:

- One group contains 1--64 slots, one exact request/alignment shape, and a
  stride of at least two pages. One-page objects remain slab policy.
- The reusable encoding admits at most `2^20 - 1` pages per slot and requires
  the complete fixed-stride range to remain inside the configured 32-bit page
  window. The baseline medium mechanism admits 2--512 pages; the current G1
  public policy sends 9--256-page requests to prepared medium. Large remains
  capped at 262,144 pages (1 GiB at 4 KiB).
- The publication mechanism separately caps both governed slot pages and the
  complete first-to-last-slot envelope at 262,144 pages. Its maximum scan is
  therefore linear in one bounded page dimension, not in independent slot and
  page dimensions. An unaligned envelope can intersect at most 513 geometry
  chunks; the chunk-aligned large policy intersects at most 512.
- A medium group stays inside one 512-page chunk. Its capacity is
  `floor(512 / page_count)`, capped at 64; the unused suffix is explicit
  shape fragmentation.
- A large group stays inside one generated extent class group and uses that extent class's
  immutable extent stride. Policy may cap slot count below 64 to bound retained
  committed bytes and physical sparsity.
- Page IDs, group anchors, and active references remain 32-bit compact IDs.

Common-path atomics, locks, OS calls, and payload accesses:

- Local allocation consumes `ctz(local_available)`, clears one bit, and uses
  fixed-base/stride arithmetic: zero atomics and no payload access.
- Same-owner free derives the group and slot arithmetically and sets one local
  bit: zero atomics and no payload access.
- Remote free sets one bit in the isolated remote bitmap with release ordering
  and does not touch payload.
- No common operation validates geometry, group shape, descriptor publication,
  ownership lifecycle, or VM state. Those are preparation preconditions.

Worst-case time and metadata/code-size budget:

- A consume operation is constant time. One transition handles at most 64
  slots and one medium chunk or one bounded extent-class segment.
- The implemented mechanism fits the existing dense descriptor, 32-byte
  allocation-head, 64-byte local, and 64-byte remote shadow budgets at the
  group anchor. It adds no payload metadata and no new virtual region. The
  group-local record is one availability word plus isolation padding; the
  remote record reuses the existing four-word atomic record but only word zero
  changes for a prepared group.
- The implemented medium policy adds one eight-byte `(biased group ID, exact
  requested-size key)` record to each thread. A large active record and a
  second medium group are evidence-gated.
- Medium and large share bitmap, routing, drain, and ownership-transfer code;
  only backing acquisition/retirement adapters differ.
- The initial production integration may add less than 8 KiB to the GCC DSO
  `.text`. Large integration must reuse it, and each later policy increment
  reports its own executable-section delta.

Publication, failure atomicity, and rollback owner:

- Preparation validates and claims all backing slots, commits required external
  metadata, initializes header/local/remote records, performs payload VM work,
  and publishes the complete dense descriptor route last.
- A known-safe failure clears only descriptors published by the transaction
  and releases only backing claimed by it. Uncertain VM or metadata mutation
  quarantines the exact group and retains its claim.
- Retirement first removes active/candidate selection, drains remote returns,
  proves every slot free, clears the complete descriptor route, and only then
  releases global page/extent availability.

Focused correctness, scaling, assembly, and footprint evidence:

- Model tests cover every capacity, randomized allocate/local-return/drain
  sequences, duplicate-bit rejection, exact exhaustion, and non-power-of-two
  strides.
- Concurrency tests cover remote-return/drain races, an interrupted publisher,
  owner abandonment, ownership transfer, and retirement.
- VM failure injection covers each step before descriptor-last publication and
  every rollback/quarantine boundary.
- Google Benchmarks cover local consume/return, remote OR, drain, group prepare,
  and retirement at capacities 1, 2, representative, and 64.
- Acceptance includes GCC and Clang hot assembly, metadata/TLS/`.text` deltas,
  Release allocator comparisons, faults, RSS, and remote contention.

## External layout and routing

The candidate consumes one currently unused descriptor kind for a prepared
span group. Every payload page in the group carries the same compact group
anchor and slot-page shape. Pointer-to-page shadow arithmetic therefore finds
the group without a hash table or payload header. The group header at the
anchor contains immutable owner/generation, request size, alignment, slot page
count, slot stride, and slot count. The local and remote records at that same
anchor hold separate bitmaps.

```text
payload pages
  group anchor
    slot 0: page_count user pages
    slot 1: page_count user pages
    ...
    optional unused suffix or extent class stride gaps

external metadata at group anchor
  immutable/versioned 32-byte group head
  64-byte owner-only line: uint64_t local_available
  64-byte isolated remote line: atomic uint64_t remote_available

dense descriptor for every slot payload page
  PREPARED_SPAN(group_anchor, slot_page_count, flags)
```

The descriptor identifies a container, not an individual user allocation.
Individual allocation truth lives in the external local/remote bitmaps. This is
the same separation already used by small slabs and avoids pretending that a
locally cached free run remains an ordinary live run.

## Prepare, consume, transition

```text
prepare
  classify exact shape
  claim one medium chunk range or bounded extent-class segment
  commit/initialize external group metadata
  commit required payload ranges without touching them
  publish immutable descriptors last
  publish biased active_group = group_id + 1

consume allocation
  active = active_group
  bits = local_available
  slot = ctz(bits)
  local_available = bits & (bits - 1)
  return base + slot * stride

consume same-owner free
  descriptor -> group anchor
  slot = (pointer - base) / stride
  local_available |= 1 << slot

consume remote free
  descriptor -> group anchor
  atomic_fetch_or(remote_available, 1 << slot, release)

transition
  zero active ID or empty local bitmap
  opportunistically exchange/drain remote bits with acquire
  select another partial group, prepare a new group, or use baseline fallback
```

The normal path does not change a head generation or descriptor range per
allocation. Generation changes delimit the complete group ownership lifetime.
Remote drain must merge into the owner-local bitmap without losing a racing OR;
an exchange/acquire plus release OR has the same proof shape as slab remote
return.

The head prepares a ceiling Q32 reciprocal for `stride_pages` once. Prepared
groups require at least two stride pages, so the reciprocal always fits in 32
bits, including power-of-two strides. Exact live slot bases have page offsets
`slot * stride_pages`; initialization proves the high-half multiply reconstructs
all 1--64 possible slot IDs. The repeated return therefore has no
shift-versus-reciprocal branch. Checked routing additionally reconstructs the
slot address and rejects payload interiors, stride gaps, and out-of-range
pointers before mutation.

## Descriptor-last publication transaction

The implemented transaction does not allocate a new payload or metadata page
for a group and does not reserve another VM region. It selects the group
anchor's existing 32-byte allocation-head record and existing 64-byte local and
remote records. On first use only, the common metadata transaction may commit
the native pages containing those records. Each such page is shared by many
anchors: 128 head records or 64 bitmap records at a 4-KiB native page size.

The caller enters with an exclusive, already-claimed payload envelope and owns
payload commitment and huge-page policy. Publication then performs:

```text
validate complete shape, arithmetic ceilings, and partition containment
prepare existing allocation-head metadata commit path
prepare existing local and remote metadata commit paths
prepare every descriptor commit unit intersecting a slot
initialize the exact head/local/remote records privately
preflight every governed descriptor as UNUSED or RETAINED
write the same PREPARED_SPAN(group_anchor, slot_pages, flags) route
    to every slot payload page
return the three prepared record addresses
```

Stride gaps are not payload for the group and remain unchanged. Descriptor
publication is a two-pass, no-VM operation: all governed descriptors are
validated before the first write, and the caller's exclusive backing claim
prevents a concurrent publisher. The descriptor is the external lifetime
guard for the plain immutable head. No baseline head operation may select that
record while the prepared route exists.

Failure before record initialization can leave only safely initialized shared
metadata pages. Their commit records own their normal exact failure quarantine;
the payload claim remains with the caller. A descriptor conflict after private
record initialization publishes no descriptor, restores the 32-byte head slot
to its native ordinary or large initialized form, and reports quarantine so the
caller retains the conflicting backing claim.

Retirement requires the owner to remove the group from active and candidate
selection first. It acquire-drains the isolated remote word, refuses any live
slot, preflights every descriptor against the exact prepared route, replaces
all slot descriptors with `UNUSED` or `RETAINED` from the physical flag, and
then restores the allocation-head record for baseline reuse. Only after this
return may medium/large policy publish the backing pages into a global pool.
No legitimate remote writer can remain after all slots are externally free;
a duplicate, out-of-shape, or overlapping return is quarantined rather than
silently retired.

The transition is intentionally cold and linear. It visits at most 262,144
governed descriptors (2 MiB of dense descriptor storage) and at most 513
descriptor commit units in the generic unaligned case. Persistent logical
metadata remains 160 bytes per group plus the already-budgeted eight bytes per
governed payload page. Production medium integration retains those costs after
selection; generic free still performs its deterministic dense-descriptor
lookup before selecting local or remote return.

## Historical medium integration

This section records the measured fixed-stride experiment. Production medium
no longer uses this route; see [medium-slots.md](medium-slots.md).

Medium groups use exact requested-size keys rather than a 248-entry active
table. The implemented first policy has one eight-byte active record. A zero
key and zero biased reference are the safe inactive state, including freshly
zeroed unregistered TLS. The first supported medium request after registration
claims `min(64, floor(512 / page_count))` contiguous equal slots, commits the
complete envelope without touching payload, publishes descriptors last,
publishes the active record, and consumes the first slot. Its alignment is the
already-normalized native page alignment.

A matching request consumes the group directly. Exhaustion enters the
out-of-line transition, acquire-drains the isolated remote word once, and
retries the owner bitmap. An exact request with no returned slot, or any
different requested size, uses the existing arbitrary-run allocator. The
active group is deliberately stable for the registered lifetime: even when
empty it remains prepared for reuse, and the initial policy does not replace
it with another shape. This makes generation one sufficient for this bounded
lifetime. Any later replacement policy must publish a nonwrapping generation
and prove that stale remote returns cannot be misattributed.

Same-owner free performs descriptor-to-anchor routing, reconstructs the exact
slot through the prepared Q32 reciprocal, and ORs the owner-local bit. Remote
free performs the same metadata-only route and one release OR in remote word
zero. Owner close first drains remote bits and refuses to close while any slot
is live. Once empty, it removes the active reference, retires the descriptor
range, restores the native run-head slot, releases the complete page-arena
claim as retained pages, and then continues normal chunk/domain close.
Abandonment leaves the stable external group discoverable; the existing reaper
uses the same reconciliation and retires it only after final remote return.

Cold statistics derive each slot's state from the two bitmaps. They report the
exact request key as live requested bytes and slot-page capacity as usable
bytes. `calloc` clears a selected slot because a container-level fresh-zero bit
cannot prove that a reused slot stayed zero. Prepared `realloc` reuses existing
slot capacity or moves; only baseline single-run allocations attempt adjacent
in-place resize.

The group packs equal slots prospectively, preferring dense pages. Cold or
mixed shapes keep using the existing arbitrary-run allocator. This hybrid is
important: always grouping page runs would trade the current page-bitmap
packing for up to `page_count - 1` unused suffix pages per chunk. The initial
group is therefore a deliberately simple policy experiment, not a general
promotion policy. Its one-group capacity limit is measured below.

## Large integration

Extent classes already provide equal-stride extents and compact arithmetic routes.
Preparation batch-claims a bounded contiguous subset from one existing atomic
extent class group, then transfers those slots to stable thread ownership. Per-slot
allocation/free uses the prepared local/remote bitmaps; the original shared
extent class bits are touched again only when the complete prepared group retires.

The capacity policy is byte-budgeted. A 1-GiB extent class must not retain 64 slots per
thread merely because the bitmap can represent them. Initial experiments must
compare capacities 1, 2, 4, and a bounded byte budget against throughput,
committed bytes, RSS, faults, and cross-thread reuse. Stable NUMA ownership and
first touch follow naturally.

## Implementation sequence

1. **Implemented:** add the immutable private group head, one-word 64-slot
   local mechanism, isolated remote OR/drain mechanism, checked arithmetic,
   deterministic model, concurrency test, and Google Benchmark coverage.
2. **Implemented:** add the prepared-span descriptor kind, allocation-head
   plane view, and descriptor-last publication/retirement transaction with VM
   failure injection. It reuses existing planes and restores the shared head
   slot after route removal.
3. **Implemented:** integrate one active medium group plus baseline fallback,
   local return, remote return/drain, retirement, abandonment, statistics,
   `calloc`, and `realloc` routing.
4. **Measured:** compare exact medium sizes and batches before changing
   active-group count or promotion policy. One group wins within capacity but
   the baseline spill is too expensive beyond capacity.
5. Adapt extent-class batch claim/release to the same group mechanism and repeat
   lifecycle/concurrency coverage.
6. Continue shrinking/inlining only the route/consume wrappers justified by
   assembly and `.text` evidence. The first medium public hit is already inline.

## Implemented mechanism evidence

The mechanism has three external records and no payload bytes:

| Record | Bytes | Writer while published |
|---|---:|---|
| Immutable head | 32 | preparation/retirement transaction only |
| Local availability | 64 | owner thread only |
| Remote returns | 64 | remote release ORs; owner acquire drain |

This is 160 bytes per governed group, or 2.5 bytes per slot at capacity 64;
capacity one deliberately pays the complete 160-byte isolation cost. These
records reuse already reserved planes, so the mechanism adds no mapped virtual
region. Dense routing uses the existing eight bytes per governed payload page.
Physical metadata commitment is
native-page granular: the first isolated anchor can make one head page, one
local page, and one remote page resident (12 KiB at 4 KiB), subsequently shared
by up to 128 head records and 64 records in each bitmap plane. Runtime policy
must measure this sparse-plane amortization rather than reporting only the
logical 160-byte record cost.

Fourteen focused GoogleTests cover layout, capacities 1/2/23/64, power-of-two and
non-power-of-two strides, exact-base validation, invalid and corrupt shapes,
100,000 deterministic randomized owner operations, duplicate/overlapping
returns, out-of-shape remote corruption, and four remote producers racing the
owner drain. Publication tests cover an ordinary group crossing descriptor
chunks, every fallible VM commit, a descriptor conflict, production ceilings,
partition containment, retirement/reuse, and the existing large shadow planes.
The complete 454-test development suite passes. Focused ASan+UBSan and TSan
suites pass, as do dependency-aware clang-tidy, clang-format, dependency-free
Release, and MinGW Windows x64 compilation.

On the pinned WSL2 AArch64 host, the seven-repetition GCC Release median for a
nine-page local allocate/return recycle is 5.42--5.47 ns across capacities
1, 12, and 64. A remote return plus owner drain median is 12.2 ns. These calls
include payload-address calculation and reciprocal slot reconstruction but no
runtime classification, descriptor lookup, VM work, or payload access; they
are mechanism evidence, not allocator results. GCC and Clang AArch64 assembly
contain no call, atomic, lock, or OS operation in the local loop. The consume
side has one exhaustion branch; local return uses the prepared group base and
one high-half reciprocal multiply. The complete prepared mechanism contributes
84 bytes of ordinary object `.text` and 4,248 bytes of cold
`.text.unlikely`: 1,884 bytes for consume/return validation, 1,372 for
descriptor ranges, and 992 for plane publication. Runtime policy does not yet
reference these cold publication objects, so archive extraction omits them
from `libnalloc.so`. The descriptor kind/constructor raises shared-library
`.text` by 128 bytes to 92,348 bytes; `.tbss` and `.bss` remain 448 and 1,224
bytes.

Commands, all samples, environment, footprint, limitations, and gate results
are recorded in
[`benchmark-results/2026-08-26-prepared-span-wsl2-aarch64.txt`](../../benchmark-results/2026-08-26-prepared-span-wsl2-aarch64.txt).
Publication transition results and its separate footprint report are in
[`benchmark-results/2026-08-26-prepared-span-publication-wsl2-aarch64.txt`](../../benchmark-results/2026-08-26-prepared-span-publication-wsl2-aarch64.txt).

## Integrated medium evidence

The production checkpoint adds eight bytes to `nalloc_thread` (432 bytes) and
therefore to allocator TLS (456 bytes). It adds no process BSS, payload metadata,
virtual region, per-slot head, or per-operation counter. On the GCC Release
build, the complete DSO `.text` is 100,156 bytes: 7,808 bytes above the
92,348-byte descriptor-publication checkpoint. This narrowly satisfies the
initial integration budget of less than 8 KiB, but an 8.6% DSO increase is not
small enough to ignore. Large integration must reuse these objects rather than
clone them, and the next medium-policy change must report its incremental
`.text` separately.

The GCC and Clang inlined public medium hits have one exact-key branch and one
bitmap-exhaustion branch. After the key match they reconstruct the local record
from the biased 32-bit page ID, load the owner word, use `rbit`/`clz`, clear one bit, and
calculates the slot address. GCC emits no call, stack frame, atomic, division,
descriptor access, OS operation, or payload access on that allocation path.
The generic local free performs the required dense descriptor route and uses
one Q32 high-half multiply before its ordinary local OR. Integrated
allocation-runtime Google Benchmarks, which include policy routing and generic
free, report 7.76--7.80 ns median CPU time per pair from 32,769 through
1,048,575 bytes.

Seven separate-process Release repetitions give these wall-time medians:

| Request / batch | nalloc | system | jemalloc | mimalloc |
|---|---:|---:|---:|---:|
| 32,769 / 1 | 9.608 ns | 10.362 ns | 95.194 ns | 10.551 ns |
| 32,769 / 16 | 5.388 ns | 12.770 ns | 44.864 ns | 13.006 ns |
| 1,048,575 / 1 | 9.616 ns | 10.151 ns | 85.217 ns | 10.242 ns |

These exact repeated shapes remain inside the prepared group and validate the
mechanism hypothesis only. At 1,048,575 bytes the two-slot group records a
6.579-ns median at batch two, but batch four spills two allocations through the
baseline transaction and takes 311.894 ns/pair versus jemalloc's 103.720 ns.
That is the selected next medium-policy problem. It does not justify a large
active table: first compare a second same-shape prepared group or one bounded
replacement/candidate against committed bytes, RSS, faults, TLS bytes, and
`.text`. System and mimalloc capacity-overflow runs are intentionally not
accepted from this session because their one-allocation VM fallback made the
mandatory warmup disproportionately long. TCMalloc remains unavailable.

The complete development suite is now 460/460, including integrated payload
commit and prepared-plane commit failures, exact/mismatch/exhaustion reuse,
protected-payload remote return/drain, close, abandonment/reaping, and cold
statistics. The complete command and sample record is in
[`benchmark-results/2026-08-26-prepared-medium-wsl2-aarch64.txt`](../../benchmark-results/2026-08-26-prepared-medium-wsl2-aarch64.txt).
