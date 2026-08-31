# Explicit runtime owner reclamation

Date: 2026-08-25

Status: Phase 6 checked explicit owner boundary, allocation-transition request
consumption, aggregate planner, request/report transport, initial workload
matrix, targeted pageout evidence, and bounded node coordinator complete;
checked process/manual invocation and requested owner-cache retirement complete;
default targets and pressure scheduling remain open

## Boundary

The immutable allocation runtime now exposes ordinary retained-page
reclamation without adding work to allocation or free:

```c
nalloc_retention_result nalloc_allocation_try_reclaim_owner(
    const nalloc_allocation_runtime *runtime,
    nalloc_thread *thread,
    const nalloc_retention_policy *policy);
```

The caller owns quiescence: the registered owner thread is not allocating,
freeing, draining, closing, or being abandoned while this call runs. The call
first validates the compact policy, complete runtime composition, and complete
registered thread. It then delegates the thread's stable page arena, shared
small/medium geometry, and VM backend to the bounded policy in
[retention-policy.md](retention-policy.md).

This checked boundary intentionally validates the owner arena once through the
thread contract and again through the retention transaction immediately before
selection. Manual purge is cold, and preserving the independently defensive
mechanism boundary remains preferable to folding selection into its now-
implemented process scheduling caller.

The production request path now has that narrowly scoped scheduling caller:

```c
nalloc_node_maintenance_status nalloc_allocation_owner_maintenance(
    const nalloc_allocation_runtime *runtime,
    nalloc_thread *thread,
    nalloc_retention_result *retention);
```

The immutable small runtime carries the prepared node-maintenance pointer.
After slab or variable-slot allocation state is exhausted, the out-of-line
allocation transition performs one relaxed request-word check. With no final
request it continues directly to refill. With `REPORT` or `RECLAIM`, the owner
boundary consumes the already-established registered epoch, reconstructs its
token-exact registry address, acquire-copies and validates the shared request,
validates the bounded arena while observing or reclaiming ordinary retained
pages, and release-publishes one report. It does not repeat runtime, node-pool,
or thread geometry validation. This is a cold safe point, not a check in
repeated prepared allocation or any free path.

After accepting a request and before observing ordinary retained pages, the
owner now consumes its already-established complete allocation state. It walks
only its variable-container chain, drains external slab remote words, and
linearly retires consecutive empty current/queue-head slabs. After a live
current it retires at most one empty interior slab for that class, avoiding a
repeated prefix scan. It does not reconstruct a live owner from the shared
extent pool. Exact ownership, race, bounds, and Release evidence are in
[owner-cache-retirement.md](owner-cache-retirement.md).

```text
mechanism and policy owner:
    node transport owns publication; owner retention owns observation/reclaim;
    allocation transition only supplies the safe point
mutation and cache-line ownership:
    owner mutates its arena and report word; the no-request transition only reads
input dimensions and production ceilings:
    one request, one token-exact record, at most eight chunks / 4,096 pages
common-path atomics, locks, OS calls, and payload accesses:
    prepared malloc/free unchanged; exhausted allocation performs one relaxed load;
    requested owner work has no lock/wait/payload access and VM only for RECLAIM
worst-case time and metadata/code-size budget:
    bounded owner scan; one immutable runtime pointer; no TLS or per-owner growth;
    cold regime dispatch is outlined so the no-request path does not spill its arguments
publication, failure atomicity, and rollback owner:
    exact retention transaction owns VM failure/quarantine;
    output and report publish only after a complete observation
focused correctness, scaling, assembly, and footprint evidence:
    no-request, report-before-refill, exact reclaim/report, Release benchmark,
    transition assembly, DSO/object size, sanitizer and portable builds
```

## Deliberate scope

The checked `nalloc_allocation_try_reclaim_owner` mechanism remains a narrow
physical transaction over already-`RETAINED` ordinary pages. The requested
owner-maintenance composition now explicitly orders logical cache retirement
before calling that physical policy. It drains variable and slab returns and
retires empty logical units, but it still does not reclaim shared large-zone
extents, choose a default retention target, or schedule itself. Shared extent
reclamation remains the coordinator's separate exact transaction.

This keeps logical return, density policy, owner physical reclamation, and
shared-large physical reclamation independently measurable without adding a
hidden counter or conditional to malloc/free.

The hook adds no per-owner state and does not change the 24-byte immutable
allocation runtime or current 448-byte registered-thread record. The small
runtime gains one immutable maintenance pointer and is 56 bytes; existing
process-root alignment absorbs it, retaining the 960-byte process root. Its
mutation and failure behavior are exactly those of the retention policy: at most eight
chunks, 4,096 pages, eight exact VM calls, and failure quarantine owned by the
exact page-arena transaction. Payload is never accessed.

## Correctness coverage

The invalid-state test proves an inactive thread and missing policy return a
zero-progress `INVALID` result. The mixed-regime platform test holds:

- one live small object on a protected ordinary payload page;
- one protected, fully retained 512-page ordinary chunk;
- one protected retained shared-large extent.

The hook decommits only the 512 retained ordinary pages. External statistics
show the small object remains live and the shared-large retained page/extent
counts remain identical. The test leaves all three payload regions inaccessible
during allocator bookkeeping, proving the composition stays metadata-only.

## Cost and footprint

Eleven-repetition optimized WSL2 AArch64 median CPU times for one described
owner chunk and a no-work soft limit are:

| Boundary | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| Direct retention mechanism | 1.57 us | 1.52 us |
| Checked allocation-runtime hook | 2.74 us | 2.88 us |
| Checked-composition delta | 1.17 us | 1.36 us |

The production request boundary avoids that repeated complete runtime/thread
validation because the allocation transition already owns a prepared epoch.
For one described chunk its metadata-only `REPORT` median is 1.46 microseconds
with GCC and 1.71 microseconds with Clang. The preceding direct-policy and
checked-hook medians in the same seven-repetition run are 0.94/1.16 and
1.70/2.24 microseconds respectively. This comparison is boundary cost, not an
allocation-throughput result.

Both rows use the same fixture and metadata shape. The delta is the complete
runtime/thread validation plus a second compact policy validation. This is
accepted for an explicit cold manual boundary and is not malloc/free overhead.
If a measured process coordinator makes repeated calls under one already-
validated quiescent epoch, a narrowly scoped trusted batch API can be evaluated
then.

The checked validation reads existing atomic registry and lifecycle snapshots.
It performs no new atomic RMW, shared publication, retry loop, or wait; the
quiescent owner remains the only writer to ordinary local state.

Against commit `a9a2905`, `allocation_runtime.c.o` and the complete core archive
grow by 196 bytes with GCC and 184 bytes with Clang, including unwind tables.
The hook has 140/136 bytes of GCC/Clang executable text and 56/48 bytes of
unwind data. Existing allocation, local-free, and checked-free symbol sizes are
unchanged.

Raw commands, variability, and object accounting are in
[`benchmark-results/2026-08-25-runtime-reclamation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-runtime-reclamation-wsl2-aarch64.txt).
The production safe-point timing, GCC/Clang assembly, DSO growth, and unchanged
malloc/free/TLS sizes are in
[`2026-08-30-owner-maintenance-safe-point-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-owner-maintenance-safe-point-wsl2-aarch64.txt).

## Next boundary

The first controlled real-runtime workloads are complete in
[retention-workloads.md](../experiments/retention-workloads.md). Whole-chunk
reclaim removed 2 MiB and dense refill used one huge-page fault. Reclaiming 448
pages around a 256-KiB survivor removed 1.75 MiB, but split huge backing and
made immediate refill take 448 native-page faults. This supports the existing
whole-chunk-first selector while leaving automatic thresholds unset.

The first reuse-delay, eight-cycle phase-change, and delayed-collapse profiles
are now recorded in
[retention-delay.md](../experiments/retention-delay.md). Time alone did not
change retained or reclaimed physical state through one second; each sparse
reclaim repeated 448 faults, while dense refill regained huge backing only
asynchronously in the 30-second observation.

The full owner-arena ceiling profile is now recorded in
[retention-ceiling.md](../experiments/retention-ceiling.md). Targets from zero
through eight retained chunks produce exact 2-MiB RSS/huge-page and one-fault
increments without policy drift.

Targeted mapping-scoped pageout behavior is recorded in
[targeted-pageout.md](../experiments/targeted-pageout.md). It bounds
selected-page RSS/refault behavior without claiming a real pressure signal.

The stateless aggregate planner in
[node-retention-budget.md](node-retention-budget.md), generation-tagged
transport in [node-maintenance.md](node-maintenance.md), bounded coordinator,
and checked process/manual invocation are implemented. Allocation transitions
consume owner requests; the Linux public boundary advances one generation and
never waits for a paused owner or another purge caller. See
[process-reclamation.md](process-reclamation.md). Owner safe points now walk
the complete live variable-container chain, drain external slab returns, and
retire proved-empty logical units before observation; see
[owner-cache-retirement.md](owner-cache-retirement.md). Default retained
targets, invocation cadence, multi-node publication, and platform pressure
adapters remain later policy layers. Unified medium/large variable containers
retain their separate exact available-extent transaction and bounded physical
policy; neither is hidden inside this ordinary owner hook. See
[large-retention.md](large-retention.md).
