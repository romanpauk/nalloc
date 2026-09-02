# Derived allocation statistics

Date: 2026-08-27

Status: exact quiescent ordinary-owner and global variable-slot snapshots
implemented; Phase 6 resident/pressure telemetry remains deferred

## Boundary

The statistics boundary derives state from existing external metadata. It adds
no counter, pointer, cache line, runtime field, owner field, per-page field, or
per-allocation field. Allocation, local free, remote free, and VM lifecycle
symbols are unchanged. Both calls are cold, noinline, allocation-free, and
leave caller output unchanged on failure:

```c
nalloc_allocation_try_owner_statistics_snapshot(runtime, owner, &output);
nalloc_allocation_try_extent_statistics_snapshot(runtime, &output);
```

The scopes are intentionally separate. Ordinary small state is owned by a
supplied registered domain and has no global pointer registry. The first call
therefore reports exactly one quiescent owner's at-most-eight chunk arena. The
shared variable-slot backing partition is already global and pointer-free, so
the second call reports medium- and large-policy allocations together under
global slot-operation quiescence. A later process API can aggregate owner
results while scanning that pool once; this checkpoint does not add a global
owner list merely for statistics.

The 96-byte owner output and 96-byte variable-slot output are caller storage, not
allocator metadata. They use 64-bit totals and contain no pointers.

## Consistency and derivation

Exact owner inspection requires that owner to stop allocating, freeing, and
draining while the call runs. Remote return publishers must also be quiescent.
Exact extent inspection requires all page-slot allocation/free operations to be
quiescent. Acquire lifecycle reads still validate every shared publication.
Transient or inconsistent state rejects the snapshot rather than spinning,
locking, repairing state, or returning a deceptively exact result.

The reusable bitmap snapshot loads each isolated remote word without draining
it, rejects overlap with owner-local free bits, and derives:

```text
live = slot_count - local_available - remote_pending
```

This adds a `live` field to the existing cold slab snapshot using its prior
tail padding, so that snapshot remains 12 bytes. Small requested sizes are not
recoverable: the fundamental no-payload-metadata design records class stride,
not every original request. Owner statistics therefore expose exact live
object count and live usable bytes. Fragmentation benchmarks must retain their
request stream to compute requested/live ratios; adding per-object requested
size solely for statistics would violate the footprint goal.

The owner scan validates the arena, lifecycle records, page bitmaps, complete
descriptors, slab bitmaps, and owned slab heads/return maps. It
distinguishes fresh available, retained, quarantined, and
allocated-but-unresolved ordinary pages. Remote-pending slab objects and
returned-start medium runs are logically free and reported separately from live
objects/runs. Described and definitely committed pages remain visible even
while an owner has not yet drained those returns.

The extent scan first validates the immutable directory and every authoritative
group bitmap, then visits backing extents arithmetically. Available extents with
no materialized head are skipped without touching an uncommitted shadow page. A
stable `AVAILABLE` head contributes its retained physical prefix. A stable
`OWNED` container marker validates its first segment and scans the bounded
dense descriptor range. Every exact `SLOT_RANGE` start supplies requested
bytes and page-rounded usable bytes; the start segment's local/remote bit says
whether the run is live or logically returned. Committed container pages minus
live run pages are retained payload, including returned runs, alignment gaps,
and unused tails. A claimed extent whose head cannot be resolved is unresolved.
Quarantined and unresolved extents are counted, but their physical pages are
not guessed.

## Cost and ceilings

The owner scan is bounded by 8 chunks, 4,096 descriptors, 40 active size
classes, and four remote bitmap words per slab. The global scan is bounded by
the generated maximum of 1,510 groups × 256 extents; each owned slab
adds a linear scan of at most 262,144 dense descriptors and constant work per
live/returned run start. The current G1 profile contains 112 groups and 24,004
backing extents.

The previously recorded fixed-slot extent snapshot timing and binary delta are
historical and do not describe this page-container scanner. New optimized
GCC/Clang representative and ceiling measurements are required. Statistics are
cold diagnostic work and never allocation latency.

The earlier fixed-slot scanner grew the archive by 3,128/3,692 GCC/Clang text
bytes against commit `6cf8e77`. Those object deltas are retained as historical
evidence only; they do not describe the variable-slot descriptor scan and must
not be reported as its footprint.

## Verification

Focused GoogleTests freeze output layouts, preserve outputs on invalid calls,
derive disjoint local/remote bitmap state and cover a mixed
small/medium/large-policy lifetime. The mixed test protects every payload
range while snapshots observe a live small object, remote-pending small object,
live then returned medium range, and a live then logically returned large-policy
range inside one retained container. A separate protected-payload test fills the
eight-chunk owner production ceiling with 4,096 described medium pages.

At the 2026-09-02 vocabulary migration, all 536 development CTest entries and
all 535 ASan/UBSan CTest entries pass, including the actual interposition child.
The GCC and Clang Release benchmark targets, dependency-aware clang-tidy,
dependency-free GCC Release, and Windows x64 cross-compilation pass. The prior
focused TSan evidence remains applicable because the migration changes no
operation, memory order, ownership boundary, or structure layout.

Historical scanner commands, compiler versions, variability, and footprint are
in
[`benchmark-results/2026-08-25-allocation-statistics-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-allocation-statistics-wsl2-aarch64.txt).
The variable-page Release build context is in
[`2026-08-27-variable-large-consolidation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-27-variable-large-consolidation-wsl2-aarch64.txt).

## Next boundary

Phase 6 now has an exact owner-retained eager transaction documented in
[retained-reclamation.md](retained-reclamation.md) and compact bounded selection
in [retention-policy.md](retention-policy.md). These snapshots can validate the
eventual runtime thresholds without becoming mandatory counters. Persistent
high-water marks, purge hooks, and OS-backed RSS/residency telemetry remain
optional work and must not silently add writes to normal allocation/free paths.
