# Hierarchical backing containers and geometry-scale extents

Status: approved next architecture; documentation only, production still uses
the fixed ordinary/large partition and generated 256-KiB--1-GiB backing zones,
2026-08-31

## Decision

Separate allocation representation from backing ownership.

- Requests through 32 KiB continue to use the generated fixed-slot slab
  classes.
- Larger ordinary requests continue to consume exact native-page slots from
  one owner-local cursor. The current 1-MiB medium/large distinction remains a
  target-selection experiment, not a different mechanism.
- Backing is acquired as a power-of-two container from a fixed-geometry binary
  hierarchy. Once one container is owned, its subdivision is owner-local and
  user allocations are exact-size; buddy rounding is not charged to the user
  allocation or physically committed.
- The first production leaf is 16 MiB on a 4-KiB-page profile. It contains
  eight existing 2-MiB geometry chunks. A chunk may hold fixed-slot slabs or
  the existing variable page-slot mechanism. Empty chunks may change use
  without moving or touching payload.
- Allocations beyond the compact `SLOT_RANGE` encoding use one new `EXTENT`
  start descriptor and an external extent head. The head carries a 64-bit
  requested size and a 32-bit page count, removing the current 1-GiB public
  ceiling without widening the common eight-byte descriptor.

The hierarchy is a backing mechanism, not a recursive malloc fast path. A
thread repeatedly consumes its current slab or variable cursor. It enters the
hierarchy only when that state is exhausted or when a request cannot use the
compact slot-range form.

## Change contract

Mechanism and policy owner:

- A new backing-container mechanism owns arithmetic node IDs, binary
  split/claim/release/coalesce transitions, and guarded node-lifecycle
  metadata. It does not choose size classes, cursor refill sizes, retention,
  NUMA placement, or discard timing.
- The owner-local container mechanism owns subdivision of a claimed node into
  16-MiB leaves and each leaf into eight 2-MiB chunks. It supplies exact page
  ranges to the existing fixed-slot and variable-slot slab mechanisms.
- Allocation policy owns the 32-KiB fixed-slot boundary, compact
  `SLOT_RANGE`/`EXTENT` cutover, minimum backing-container level, growth
  target, density direction, and the threshold at which an empty owned
  container is returned to the shared hierarchy.
- VM policy owns lazy payload commitment, whole-2-MiB huge-page advice,
  retention, discard, and decommit. Logical subdivision never implies a VM
  operation.

Mutation and cache-line ownership:

- One shared atomic lifecycle word governs each unowned hierarchy node.
  Claimers, splitters, coalescers, and releasers modify only that deliberately
  shared record.
- A successful node claim release-publishes one stable owner and generation.
  All subdivision metadata below that owned root is then written only by that
  owner until abandonment or explicit release.
- One 64-byte external parent record governs each initialized 16-MiB leaf. It
  contains owner-only child-use and availability summaries; it is not placed
  in TLS or payload.
- Existing slab/segment local records remain owner-only. Existing remote
  return lines remain the only cache lines written by remote frees.
- An `EXTENT` return uses the existing owner/remote separation at its starting
  address: same-owner return is ordinary owner-local mutation; cross-owner
  return is one release operation in the isolated remote record.

Input dimensions and production ceilings:

- Native page size remains a runtime geometry property. The concrete numbers
  below use 4 KiB.
- One geometry chunk is 512 pages, or 2 MiB.
- One first-stage parent is eight chunks, or 16 MiB.
- A G16 payload contains at most `2^20` 16-MiB leaves. A full binary hierarchy
  over those leaves contains fewer than `2^21` nodes and has depth 20.
- Node IDs and page IDs are 32 bit with the all-ones invalid sentinel.
- A compact `SLOT_RANGE` remains limited to 20 page-count bits and a 32-bit
  requested size. The representation ceiling remains 1 GiB on 4-KiB pages;
  this ceases to be a public allocation ceiling.
- An `EXTENT` uses a 32-bit page count and 64-bit requested size. The maximum
  accepted request is the minimum of the selected payload profile, `SIZE_MAX`,
  and `UINT32_MAX` native pages, after guards and checked alignment. On a
  4-KiB G16 profile this is below 16 TiB rather than 1 GiB.
- One owner has a fixed external manifest of at most 64 owned hierarchy roots.
  Acquisition policy grows requested root size geometrically before consuming
  another manifest entry. This is a production ceiling and must have an exact
  exhaustion test; it is not permission for a growing linear search on the
  allocation path.

Common-path atomics, locks, OS calls, and payload accesses:

- Small allocation/free does not change.
- Compact variable allocation/free does not change.
- A same-owner `EXTENT` free performs no atomic operation, OS call, global
  mutation, or payload access.
- A cross-owner `EXTENT` free performs one release return operation and no
  payload access. The owner acquire-drains it outside the allocation fast path.
- Backing-tree claim/split/coalesce, metadata commitment, payload commitment,
  and huge-page advice are cold transitions. No path uses a mutex, spinlock,
  wait loop, tree of pointers, or payload header.

Worst-case time and metadata/code-size budget:

- A G16 backing search or split descends at most 20 levels. It never scans all
  leaves. A transient node is skipped rather than polled.
- A binary split prepares two child records. A coalesce transaction claims two
  available siblings or rolls back the one it acquired; it never holds an
  independently growing set of partial claims.
- An exact extent range has at most two partial 16-MiB boundary leaves. Its
  complete interior is represented by the canonical binary cover of the
  range, containing at most twice the tree depth rather than one record per
  page.
- The proposed hierarchy lifecycle plane is one eight-byte word per binary
  node: less than 16 MiB across a complete 16-TiB/16-MiB-leaf G16 hierarchy,
  or less than 0.0001% of governed payload. Pages remain lazily committed.
- One 64-byte parent record per 16 MiB reserves 64 MiB across G16 and costs
  0.000381% per initialized leaf. Existing eight 128-byte chunk page records
  cost another 1,024 bytes per 16 MiB; the dense descriptors retain their
  existing 32-KiB-per-16-MiB base cost.
- One 32-byte extent head is indexed by its 16-MiB-aligned start leaf. A dense
  G16 reservation would be 32 MiB and 0.000191% of governed payload, committed
  lazily only for used head pages. The existing local/remote planes supply
  return records and do not grow.
- The proposed 64-entry owner-root manifest uses eight bytes per compact
  node/generation entry: 512 bytes per owner and just under 2 MiB across the
  existing 4,095-owner production ceiling. It occupies a separate lazily
  committed owner-indexed plane and does not grow `nalloc_thread`.
- The first implementation slice may add at most one shared slow dispatcher
  and one hierarchy transaction object. Any duplicate fixed/variable backing
  preparation must be removed before accepting the slice. Optimized `.text`
  growth is an acceptance result, not an unbounded allowance.

Publication, failure atomicity, and rollback owner:

- A shared splitter claims `AVAILABLE -> SPLITTING`, commits and initializes
  both child lifecycle records, then release-publishes `SPLIT`. Known failure
  restores `AVAILABLE`; uncertain metadata state quarantines that subtree.
- A claimant acquire-claims one complete available node, prepares the owner's
  manifest and root metadata, then release-publishes `OWNED(owner,
  generation)`. The root is invisible to owner allocation until manifest and
  subdivision metadata are complete.
- A coalescer claims both available siblings into a parent-tagged transient
  state. Failure to claim the second sibling restores the first. After both
  children are unavailable to claimers, it publishes the parent available and
  retires the child generation. No caller waits for a paused coalescer.
- A 16-MiB leaf-use change first removes the child from selection, drains
  remote returns, and proves its current allocation form empty. It prepares
  every destination metadata page before replacing descriptors and publishing
  the new child use. Known failure leaves the old empty form reusable;
  uncertain publication quarantines the exact 2-MiB child.
- An `EXTENT` transaction reserves an exact external range, prepares the head
  and start descriptor, commits only the required payload range, and publishes
  the head and descriptor last. Known failure returns only reservations made by
  that transaction. Uncertain VM or publication state quarantines the
  canonical range cover while preserving cleanup ownership.

Focused correctness, scaling, assembly, and footprint evidence:

- Independent models cover node split/claim/release/coalesce and 16-MiB child
  use under deterministic randomized operations.
- Failure injection covers every metadata and payload VM step before
  publication and every rollback/release failure.
- Concurrency tests pause split, claim, coalesce, remote return, owner exit,
  and reaping at every published state and prove that other subtrees continue
  without waiting.
- Protected-payload tests prove subdivision, repurposing, return, drain,
  retention, and extent free never access payload.
- Release benchmarks cover local hierarchy refill, small/variable phase
  change, exact extent create/free, retained cross-form reuse, contention on
  independent and shared roots, and the complete G16 depth.
- Acceptance records GCC and Clang public hot-path assembly, DSO `.text`, TLS,
  BSS, hierarchy metadata commitment, minor faults, RSS, and huge-page state.

## Backing geometry

The shared hierarchy is binary because a claimed or released node then has at
most two independently changing children. This bounds a split or coalesce to
two shared records and avoids a multiword buddy transaction.

```text
G16 payload backing tree

level 20        profile root/forest, below 16 TiB after guards
   ...          binary backing containers
level 0         16 MiB owned container
                  8 x 2 MiB geometry chunks
                    512 x native pages
```

The payload profile may require a small forest rather than one exact root after
guards and immutable exclusions. Bootstrap generates canonical root IDs and
level limits for the selected profile. Address conversion is arithmetic:

```text
leaf_id       = (address - payload_base) >> 24
chunk_in_leaf = ((address - payload_base) >> 21) & 7
page_in_chunk = ((address - payload_base) >> page_shift) & 511
```

Node records contain no pointers. A `(level, first_leaf)` pair identifies a
container, and a compact node ID reconstructs that pair through generated
level offsets. The hierarchy may use advisory summary bits, but authoritative
state remains in bounded lifecycle records and a stale summary cannot hide all
eligible nodes.

## Owned 16-MiB container

The 16-MiB leaf is the first implementation boundary because it exactly joins
the current eight-chunk owner arena and current 16-MiB large target. Its eight
2-MiB children have these externally published uses:

```text
FREE_RETAINED   logically free; payload may remain committed/resident
SMALL           page ranges back fixed-slot slabs
VARIABLE        one or more exact variable page-slot ranges
EXTENT          covered by a geometry-scale allocation
TRANSITION      cold exclusion; never selected or waited upon
QUARANTINED     terminally unavailable until heap teardown
```

`SMALL` and `VARIABLE` are policy hints for page selection, not free-routing
tags. The dense descriptor at the exact user pointer remains authoritative for
`free`: `SLAB`, `SLOT_RANGE`, or `EXTENT`. A 16-MiB parent may therefore hold
small chunks at one end and variable chunks at the other while retaining
application-page separation and a contiguous center for growth.

Initial density policy fills small chunks from low child IDs and variable
chunks from high child IDs. An extent consumes a contiguous child range. This
opposing direction maximizes the remaining contiguous range without moving
live objects. A fragmented parent is skipped when it cannot satisfy the
requested range; policy does not scan or repair it on every allocation.

Whole 2-MiB children remain the preferred huge-page and discard unit. Ordinary
retention does not decommit a child merely because its allocation use changes.
Under explicit pressure, policy may reclaim exact base-page ranges, but the
default density path preserves complete huge-page candidates.

## Prepare, consume, and transition

The hierarchy does not replace current state prepared for repeated use:

```text
small hit
    class -> current slab -> slot

variable hit
    current page cursor -> exact page count -> start descriptor

transition
    current 16-MiB container -> suitable 2-MiB child/range
    or owner manifest -> another owned root
    or shared hierarchy -> claim/split one root
```

The variable cursor names a reserved range inside an owned container, not the
complete backing container. Unconsumed prefix/suffix pages are returned to the
owner-local container mechanism when the cursor transitions; they are not
silently stranded behind the cursor. Returned allocation ranges remain in the
existing local/remote bitmap mechanism until owner drain proves an exact range
reusable.

This is deliberately different from the retired ordinary-chunk medium engine.
That engine searched and reconstructed page ranges on repeated allocation.
The new hierarchy only supplies a range at exhaustion; repeated requests still
use the single variable cursor and one start-descriptor store.

## Geometry-scale extent representation

The common eight-byte descriptor remains unchanged for slabs and compact
variable ranges. A new descriptor kind contains only the information needed to
find the external head for an exact, 16-MiB-aligned extent start. The head is
in a separate guarded plane so repurposing no longer depends on the current
ordinary/large C-object-type partition of the slab/head plane.

Conceptual 32-byte head fields are:

```text
atomic lifecycle/generation       8 bytes
requested size                    8 bytes
page count                        4 bytes
owner token                       4 bytes
backing-root generation/flags     4 bytes
alignment shift and reserved      4 bytes
```

The exact layout is frozen only after compile-time size assertions and
GCC/Clang assembly show that it does not enlarge common free routing. The head
stores no payload pointer. Start address, end address, and canonical hierarchy
cover are reconstructed with checked unsigned arithmetic at publication and
with established preconditions on trusted free.

Only the start page receives `EXTENT`. Interior payload pages do not receive
per-page heads and allocation does not perform work proportional to requested
bytes. Complete 16-MiB interior leaves are reserved through hierarchy state;
only at most two boundary leaves need native-page bitmap changes. The extent
head's `(start, page_count)` reconstructs the same canonical cover during free,
realloc, statistics, reclamation, and recovery.

`realloc` may grow in place when the immediately following owner-local range is
available and alignment remains valid. It claims the complete suffix before
fallible commitment and preserves the old head until the replacement shape is
ready. Shrink publishes the smaller head before returning the suffix. Otherwise
it allocates a replacement, copies user-visible bytes, and preserves the old
allocation on failure.

## Retention and repurposing

Logical free first returns capacity to the owner container. Physical policy is
separate:

```text
live extent -> exact free -> retained owned range
retained range -> SMALL / VARIABLE / later EXTENT
retained range -> explicit discard/decommit under policy
empty owned root -> retain for owner or return to shared hierarchy
```

Repurposing is useful only when payload pages remain resident. A commit without
touch does not remove a future application page fault. The primary phase-change
acceptance test therefore touches a 64-MiB medium phase, frees it, consumes 16
MiB as small slabs from the same retained backing, and reports time, faults,
RSS, and huge-page state. The hypothesis is that shared backing approaches the
fault behavior of an aggressively retaining allocator without keeping
separate medium and small physical high-water marks.

## Incremental implementation order

1. **Model only.** Add an allocation-free binary hierarchy model, compact node
   ID geometry, exact range-cover model, production ceilings, randomized
   tests, and Release search/split benchmarks. Do not change malloc.
2. **One 16-MiB owned container.** Compose eight current 2-MiB chunk records
   under one external parent record. Keep current global acquisition and all
   requests above 16 MiB unchanged. Prove fixed and variable children can
   coexist and that the fast paths are byte-for-byte unchanged.
3. **Empty-child repurposing.** Add the external transition protocol for
   `VARIABLE <-> SMALL`, initially same-owner and only for a completely empty
   child. Replace the reciprocal phase-change decommit policies only after the
   fault/RSS comparison wins.
4. **Owner manifest and multiple roots.** Add the guarded 64-entry compact-ID
   root manifest, abandonment/reaping, geometric root-growth policy, and exact
   owner close. Keep the existing shared acquisition source until lifecycle
   tests pass.
5. **Shared backing hierarchy.** Replace the fixed ordinary/large acquisition
   partition with binary node claim/split/release and later coalesce. Verify
   skip-don't-wait progress, TSan, failure injection, independent-root scaling,
   and complete-depth bounds before routing production allocation through it.
6. **`EXTENT` representation.** Add the separate head plane and new start
   descriptor while retaining the 1-GiB public guard. Test huge mocked page
   counts without committing huge payloads; inspect common free assembly and
   footprint.
7. **Raise the public ceiling.** Extend checked API routing to the selected
   geometry limit, enable real multi-GiB sparse/touched tests appropriate to
   host capacity, and compare retained reuse and in-place resize. Only this
   step removes the 1-GiB guard.
8. **Policy tuning.** Measure compact-range/extent cutover, initial root size,
   geometric growth, density direction, empty-root retention, huge-page
   advice, and NUMA placement independently of the mechanisms.

Each step is separately mergeable. No step may retain a second production
allocator for the same allocation form after the replacement passes its gates.
