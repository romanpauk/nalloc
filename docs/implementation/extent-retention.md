# Bounded shared-extent retention

Date: 2026-08-31

Status: Phase 6 concurrent shared extent observation, caller-driven medium/large
selection, exact reclaim, aggregate scheduling, and checked process/manual
invocation implemented; pressure adapters remain open

## Boundary

The generated medium/large backing partition is shared rather than owned by
one allocator thread. Its retention policy therefore cannot use the
owner-exclusive ordinary-page pass. The implemented cold boundary is:

```c
bool nalloc_extent_retention_cursor_initialize(
    const nalloc_page_slot_runtime *runtime,
    nalloc_extent_retention_cursor *cursor);

bool nalloc_extent_retention_cursor_is_canonical(
    const nalloc_page_slot_runtime *runtime,
    const nalloc_extent_retention_cursor *cursor);

nalloc_extent_retention_report nalloc_extent_retention_reclaim(
    const nalloc_page_slot_runtime *runtime,
    const nalloc_extent_retention_policy *policy,
    nalloc_extent_retention_cursor *cursor);

bool nalloc_extent_retention_observe(
    const nalloc_page_slot_runtime *runtime,
    nalloc_extent_retention_observation *observation);
```

The caller supplies an eight-byte policy:

```text
page_goal       hard maximum pages reclaimed by this call
scan_limit      maximum extent positions inspected
reclaim_limit   maximum exact reclaim calls
reserved        canonical zero byte
```

The page goal is 1 through 536,870,912 pages, the complete G16 extent-partition
capacity. `scan_limit` is 1 through 65,535 and `reclaim_limit` is 1 through
255. A four-byte caller cursor contains the flattened pool-group index and
extent index. A 16-byte report records inspected extents, exact calls,
reclaimed extents/pages, retention outcome, and VM status. These 28 caller
bytes are the complete policy workspace. No TLS, payload bytes, pointer
collection, or allocation is added. Observation reuses four bytes of existing
extent-group padding for the monotonic summary described below; group size and
allocator-wide metadata commitment do not grow.

The page goal is a per-call amount to remove, not a retained-page target. The
aggregate coordinator computes remaining excess, invokes a bounded pass,
subtracts `reclaimed_pages`, and resamples later. This keeps global RSS,
pressure, protected-floor, and scheduling decisions outside the extent
mechanism.

## Concurrent shared observation

One caller-invoked observation covers the complete generated directory and returns
two 32-bit page counts in an eight-byte caller record:

```text
retained_pages     physical prefixes in stable empty or transitional extents
protected_pages    subset unavailable to the exact reclaim transaction
```

The extent-head atomic word now carries its committed-prefix count beside state
and generation. `AVAILABLE` contributes its exact count. An unavailable
`AVAILABLE` pool bit, `INITIALIZING`, `RETIRING`, or `QUARANTINED` contributes
the published count to both retained and protected totals. A corrupt committed
head is conservatively charged at its complete generated extent-class capacity and is
protected. `LIVE` and `OWNED` containers do not contribute: their committed
prefix is backing useful allocations, and the implemented shared mechanism can
reclaim only whole empty extents. This definition prevents live physical pages
from being mistaken for reclaimable retention.

Every general or exact group claim relaxed-stores one monotonic `searched` bit
before attempting its authoritative extent claim. Observation still reads and
validates every group snapshot, but it visits extent heads only when that bit is
set. Untouched or concurrently publishing metadata pages remain uncommitted and
are skipped. Observation never prepares metadata merely to inspect it and never
reads non-atomic head fields or payload. Each resolved head contributes one
acquire load. Existing release/acquire head publication makes state and count
one coherent observation; the scan is deliberately not a global instantaneous
snapshot. A concurrent relaxed summary miss can make one sample temporarily
stale, so aggregate policy remains level-triggered and resamples rather than
waiting or retrying a position. False positives remain safe because the bit is
never cleared.

The G1 pool contains 24,004 extent positions. The production bound remains
1,510 groups times 256 extents, or 386,560 positions, but a fresh pool performs
only the bounded group snapshots. Time is linear in groups plus extents in
ever-searched groups, with no nested owner scan, retained directory,
allocation, lock, OS call, or payload access. The atomic count uses formerly
unused head-word bits, and observation uses only an eight-byte output plus one
group snapshot on the stack. Repeated allocation/free is unchanged; a cold
container claim adds one relaxed load and, only on the first search of that
group, one relaxed store.

## Descending bounded scan

Generated extent class sizes increase monotonically from 64 to 262,144 pages. One
small arithmetic mapping finds the largest extent class whose complete extent can fit
the remaining page goal. Larger extent classes are excluded before any per-extent
inspection. The scan then walks flattened groups and extents downward, wrapping
only within the eligible extent class prefix. This prefers more reclaimed pages per VM
call and naturally favors complete 2-MiB-multiple extents when the page goal
allows them.

The caller cursor advances after every inspected extent. It prevents a later
pass from restarting over the same empty or freshly provisioned prefix. A
complete ring with no successful reclaim reports `NO_WORK`; reaching a scan,
call, or page boundary reports bounded `PARTIAL` progress. A goal smaller than
the 64-page minimum returns `NO_WORK` without inspecting an extent.

For G1 the complete backing partition has 112 groups and 24,004 extents. The
production group ceiling is 1,510, each with at most 256 extents. Time is
`O(scan_limit + reclaimed descriptor pages)` and VM calls never exceed the
eight-bit call limit. A G16-wide search may require multiple 65,535-position
passes; no growing prefix is revisited inside one call.

The pool availability snapshot is advisory and uses relaxed loads. It is only
a filter: the policy reads no non-atomic head fields. An acquire head snapshot
must say `AVAILABLE` before the exact transaction is attempted. The existing
exact pool acquire then provides ownership and observes retirement's release
publication. If allocation wins first, the exact claim fails and policy moves
on. A claimed or paused extent is skipped without polling, spinning, or
waiting.

## Exact composition and failure

`nalloc_page_slot_reclaim_extent` now accepts the remaining hard page cap and
writes the exact reclaimed prefix only on success. After exact pool claim it
can safely read the `AVAILABLE` physical prefix. A zero prefix or a prefix
larger than the cap is release-returned without a head transition or VM call.
Otherwise the existing transaction validates descriptors, performs one
decommit, publishes the zero physical prefix, and release-returns the extent.

The policy stops immediately on quarantine. VM failure preserves the exact
transaction's terminal external descriptors/head and claimed pool bit. The
report retains earlier successful progress and the failing VM status. Races and
cap mismatches are ordinary unavailable observations and consume only the
explicit exact-call budget. Payload pages may be inaccessible throughout;
tests protect complete retained extents before scanning and reclaiming them.

## Evidence and cost

Focused GoogleTests cover layout ceilings, every generated extent class boundary,
independent deterministic cursor traversal, randomized multi-pass traversal,
subminimum goals, descending whole-extent preference, call/page caps,
claimed-extent skipping, concurrent exact-claim races under TSan, protected
payload, and injected decommit failure.

The complete 484-test development suite passes. All 17 extent-head/retention
tests pass under ASan+UBSan, and the three directly shared transition/
observation tests pass under TSan. Dependency-aware clang-tidy, clang-format,
the dependency-free GCC Release build, and the MinGW Windows x64 core
cross-build also pass.

The original complete-head-scan checkpoint measured these seven-repetition
Release median CPU times on the WSL2 AArch64 development host:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| inspect one fresh extent | 26.3 ns | 27.0 ns |
| inspect 64 fresh extents | 747 ns | 753 ns |
| inspect 4,096 fresh extents | 47.094 us | 47.289 us |
| inspect complete 24,004-extent G1 ring | 274.980 us | 278.737 us |
| observe all 24,004 G1 extents | 341.834 us | 333.304 us |
| find and reclaim one 64-page extent | 31.152 us | 30.758 us |
| find and reclaim one 512-page extent | 31.505 us | 30.752 us |
| find and reclaim one 4,096-page extent | 3.548 us | 3.435 us |

Setup/retirement is outside the reclaim measurement. The timed reclaim rows
include metadata search and real decommit but exclude later payload faults.
The difference by extent class reflects where the deterministic owner-one fixture's
retained extent lies in that extent class's descending ring; it is not a general size
ranking. The scan sustains roughly 85--87 million fresh extent inspections per
second.

The production object now contains 1,928/1,988 bytes of GCC/Clang executable
text and 280/344 bytes of unwind data after adding the coordinator's explicit
cursor validator. The observer itself remains 456/464 executable bytes. The
retained-count field adds no metadata bytes. At this observation checkpoint the
coordinator APIs were not reachable from the public preload API, so only
existing cold head transitions carried the count. The later explicit purge
entry makes the graph reachable while leaving public malloc/free and TLS
unchanged; its linked delta and 64-byte control line are accounted in
[process-reclamation.md](process-reclamation.md).

The later monotonic group summary reduces a fresh G1 observation from about
342 microseconds to 0.851 microseconds and an observation with one retained
extent to 4.403 microseconds. A process REPORT decision falls from roughly
300--331 to 54.043 microseconds. The GCC DSO grows by 96 aggregate text bytes at
this checkpoint; the 64-byte group, public `malloc`/`free`, TLS, BSS, and
metadata commitment remain unchanged. Raw samples are in
[`2026-08-31-large-group-summary-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-large-group-summary-comparison-wsl2-aarch64.txt).

Raw commands, compiler versions, repetitions, and section accounting for the
new observation are in
[`2026-08-31-extent-retention-observation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-extent-retention-observation-wsl2-aarch64.txt).
Current post-composition section accounting is in
[`2026-08-31-node-reclamation-scheduling-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-node-reclamation-scheduling-wsl2-aarch64.txt).

## Next boundary

The scan deliberately adds no retained-directory publication and imposes no
retirement write beyond the existing head/pool protocol. The monotonic summary
eliminates fresh-pool head scanning without adding a cache line. A retained-only
bitmap would still make nonempty observation proportional to retained groups,
but would add up to roughly 97 KiB at the G16 ceiling and another shared
retirement publication. That trade remains unjustified until real maintenance
frequency shows the searched-group scan to be material.

The [bounded node coordinator](node-reclamation.md) now combines ordinary owner
observations with this shared observation exactly once, derives the shared
excess, invokes at most one limited pass, and requires a fresh aggregate sample
before completion. It skips unavailable owners/extents without waiting. The
checked process composition and explicit Linux manual entry point now own that
invocation; see [process-reclamation.md](process-reclamation.md). Pressure
adapters, automatic defaults, and multi-node cursor placement remain separate.
