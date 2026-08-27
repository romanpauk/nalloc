# Explicit runtime owner reclamation

Date: 2026-08-25

Status: Phase 6 checked quiescent-owner maintenance boundary plus initial
workload matrix and targeted pageout evidence complete; aggregate planning and
process scheduling remain open

## Boundary

The immutable allocation runtime now exposes ordinary retained-page
reclamation without adding work to allocation or free:

```c
nalloc_retention_result nalloc_allocation_reclaim_owner_checked(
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
mechanism boundary is preferred to adding a trusted maintenance API before a
real scheduling caller exists.

## Deliberate scope

The operation affects only already-logically-free `RETAINED` pages in the
registered owner's ordinary arena. It does not:

- drain remotely returned medium runs;
- inspect or drain remote slab bitmaps;
- retire empty slab descriptors;
- reclaim shared large-zone retained extents;
- choose a default retention policy or schedule itself.

These exclusions keep logical return, allocation-density policy, physical
reclamation, and shared-large lifetime as separate mechanisms. A future manual
process purge can explicitly order drains and slab retirement before invoking
the owner hook. A future pressure coordinator can choose a policy per pass.
Neither needs a hidden counter or conditional in malloc/free.

The hook adds no persistent state and does not change the 32-byte immutable
allocation runtime or current 456-byte registered-thread record. Its mutation and
failure behavior are exactly those of the retention policy: at most eight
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

Next implement the stateless aggregate planner specified in
[node-retention-budget.md](node-retention-budget.md). Only after its linear
ceiling behavior and footprint are accepted should a level-triggered process
coordinator and isolated platform pressure adapters be added. Coordination must
skip active owners rather than wait for them.
