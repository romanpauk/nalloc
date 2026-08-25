# Derived allocation statistics

Date: 2026-08-25

Status: exact quiescent owner and global-large snapshots implemented; Phase 6
resident/pressure telemetry remains deferred

## Boundary

The statistics boundary derives state from existing external metadata. It adds
no counter, pointer, cache line, runtime field, owner field, per-page field, or
per-allocation field. Allocation, local free, remote free, and VM lifecycle
symbols are unchanged. Both calls are cold, noinline, allocation-free, and
leave caller output unchanged on failure:

```c
nalloc_allocation_owner_statistics_snapshot_checked(runtime, owner, &output);
nalloc_allocation_large_statistics_snapshot_checked(runtime, &output);
```

The scopes are intentionally separate. Ordinary small and medium state is
owned by a supplied registered domain and has no global pointer registry. The
first call therefore reports exactly one quiescent owner's at-most-eight chunk
arena. The fixed large partition is already global and pointer-free, so the
second call reports the complete large pool under global large-operation
quiescence. A later process API can aggregate owner results while scanning the
large pool once; this checkpoint does not add a global owner list merely for
statistics.

The 128-byte owner output and 96-byte large output are caller storage, not
allocator metadata. They use 64-bit totals and contain no pointers.

## Consistency and derivation

Exact owner inspection requires that owner to stop allocating, freeing, and
draining while the call runs. Remote return publishers must also be quiescent.
Exact large inspection requires all large allocation/free operations to be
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
descriptor spans, slab bitmaps, and medium run heads. It distinguishes fresh
available, retained, quarantined, and allocated-but-unresolved ordinary pages.
Remote-pending slab objects and `RETURNED` medium runs are logically free and
reported separately from live objects/runs. Described and definitely committed
pages remain visible even while an owner has not yet drained those returns.

The large scan first validates the immutable directory and every authoritative
group bitmap. It then visits the generated extent capacity arithmetically.
Available extents with no materialized head are skipped without touching an
uncommitted shadow page. A stable `AVAILABLE` head contributes its retained
physical prefix; a stable `LIVE` head must agree with its descriptor, zone, and
page-rounded usable size. A claimed extent whose head cannot be resolved is
reported as unresolved. Quarantined and unresolved extents are counted, but
their committed pages are not guessed.

## Cost and ceilings

The owner scan is bounded by 8 chunks, 4,096 descriptors, 40 active size
classes, and four remote bitmap words per slab. The global scan is bounded by
the generated maximum of 1,510 groups × 256 extents. The current G1 profile
contains 112 groups and 24,004 extents.

On optimized WSL2 AArch64 builds, a one-chunk owner snapshot measures 1.28--1.34
microseconds across GCC and Clang. The complete current G1 large snapshot
measures 310 microseconds with GCC and 290 microseconds with Clang. These are
cold diagnostic costs and include full structural validation; they are not
allocation latency.

Against commit `6cf8e77`, the complete production archive grows from 104,416
to 107,544 text bytes with GCC and from 116,371 to 120,063 with Clang, deltas of
3,128 and 3,692 bytes including unwind tables. The dedicated statistics object
accounts for 2,576/3,168 bytes. The remaining reusable bitmap and available-head
inspection costs are 300/300 and 248/224 bytes; GCC slab composition adds four
bytes and Clang adds none. The existing allocation-runtime object remains
5,092/5,740 bytes.

## Verification

Focused GoogleTests freeze output layouts, preserve outputs on invalid calls,
derive disjoint local/remote bitmap state, inspect retained large-head physical
state, and cover a mixed small/medium/large lifetime. The mixed test protects
every payload range while snapshots observe a live small object, remote-pending
small object, live then returned medium run, live then retained large extent,
and exact committed/available page totals. A separate protected-payload test
fills the eight-chunk owner production ceiling with 4,096 described medium
pages.

The complete 407-test repository suite passes in development, ASan/UBSan, and
TSan builds. Dependency-aware clang-tidy, clang-format, the dependency-free
Release build, both GCC and Clang Release benchmark builds, and MinGW Windows
x64 cross-compilation also pass.

Commands, compiler versions, variability, and footprint accounting are in
[`benchmark-results/2026-08-25-allocation-statistics-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-allocation-statistics-wsl2-aarch64.txt).

## Next boundary

Phase 6 now has an exact owner-retained eager transaction documented in
[retained-reclamation.md](retained-reclamation.md) and compact bounded selection
in [retention-policy.md](retention-policy.md). These snapshots can validate the
eventual runtime thresholds without becoming mandatory counters. Persistent
high-water marks, purge hooks, and OS-backed RSS/residency telemetry remain
optional work and must not silently add writes to normal allocation/free paths.
