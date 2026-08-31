# Bounded owner retention policy

Date: 2026-08-25

Status: Phase 6 compact quiescent owner selection, checked runtime hook, and
aggregate planner and bounded coordinator implemented; automatic invocation
and default scheduling remain open

## Boundary

The retention policy is a cold selection layer above the exact transaction in
[retained-reclamation.md](retained-reclamation.md):

```c
nalloc_retention_result nalloc_retention_reclaim_owner(
    const nalloc_retention_policy *policy,
    nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout,
    const nalloc_vm_backend *backend);
```

The caller provides one stable, quiescent owner arena and an eight-byte
read-only value containing:

```text
retained-page soft limit       uint16_t
maximum pages per pass         uint16_t
minimum selected run           uint16_t
maximum exact runs per pass    uint8_t
reserved/canonical byte        uint8_t
```

The owner arena itself bounds every field: at most eight 512-page chunks,
4,096 pages, eight VM operations, and 4,096 reclaimed pages per call. The
12-byte caller-owned result reports the observed retained pages, attempted and
reclaimed pages/runs, VM status, and one of `NO_WORK`, `OK`, `PARTIAL`,
`QUARANTINED`, or `INVALID`. `PARTIAL` is expected when a budget, minimum-run
rule, or whole-chunk preservation rule prevents reaching the soft limit.

This checkpoint deliberately does not choose a process-wide default, maintain
an epoch, sample RSS, react to memory pressure, or schedule itself from
allocation/free. It adds no atomic, counter, pointer, timestamp, queue link, or
persistent metadata and changes no normal-path symbol.

## Validation and selection

Before the first VM operation the pass validates the complete owner arena and
captures retained counts in eight compact stack records. Each record is eight
bytes and contains a compact chunk ID rather than a pointer; the complete
summary is 64 bytes. Descriptor/bitmap agreement is checked for every described
page:

```text
UNUSED or RETAINED                logically available
SLAB, PREPARED_RUN, or QUARANTINED logically claimed
```

An inaccessible, noncanonical, mismatched, or unsupported descriptor aborts
the pass as `INVALID` before VM work. Owner quiescence makes this a stable
snapshot without locks or atomics.

The page budget is the smaller of retained pages above the soft limit and the
caller maximum. Selection then proceeds in two stages:

1. Fully retained chunks are selected in owner-entry order when all 512 pages
   fit the remaining budget.
2. Non-full chunks are scanned in descriptor order. Contiguous retained runs at
   least the minimum are selected, with the final run optionally truncated to
   the remaining page budget.

A complete retained chunk is intentionally never split solely to satisfy a
subchunk soft excess. This may return `PARTIAL` with no VM call, but it preserves
a complete reusable/huge-page candidate instead of manufacturing a physical
hole for a soft target. This rule is policy and can be compared with a future
aggressive purge profile without changing the exact reclamation mechanism.

Each selected span is passed to
`nalloc_page_arena_reclaim_retained_range()`. That mechanism exact-claims logical
bits, revalidates the span, performs one decommit, publishes fresh external
descriptors, and restores logical availability. It exclusively owns uncertain
failure quarantine. The policy stops after quarantine or any impossible exact
result and reports successful earlier progress.

## Cost and ceilings

The policy scan is bounded, but intentionally thorough. Arena canonical
validation, retained-state capture, a possible partial-run scan, and exact
transaction preflight/completion can together inspect roughly five complete
4,096-page arenas' worth of descriptor state in the worst case. Whole-chunk
selection uses only the compact summaries and skips the partial scan once its
budget is exhausted. At most eight contiguous decommit calls can occur.

Against commit `65e78f3`, the new production object and complete archive grow
by 1,556 bytes with GCC and 2,668 bytes with Clang, including unwind tables.
No existing production object grows. The public canonical check is 108/104
bytes with GCC/Clang. GCC emits the owner pass as one 1,336-byte symbol; Clang
emits 2,196 text bytes across the owner entry and its helpers. The complete
objects add 112/368 bytes of GCC/Clang unwind data. This is accepted as a cold
Phase 6 footprint checkpoint, with Clang size remaining a tuning target.

Nine-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| Validate/capture one described chunk, no work | 1.58 us | 1.55 us |
| Validate/capture eight described chunks, no work | 12.98 us | 12.48 us |
| Select/decommit/recommit one full 512-page chunk | 4.84 us | 4.72 us |

The lifecycle benchmark does not touch payload after recommit, so it excludes
future application demand faults and zeroing. The no-work measurements include
the complete canonical and cross-plane validation required by the API; they
are not per-page fast-path costs.

## Verification

Focused GoogleTests cover compact layouts and policy validation, whole-chunk
preference over an earlier partial run, preservation of a whole chunk for a
subchunk soft excess, minimum-run and page-budget behavior, exact failure
quarantine after prior successful progress, rejection of a bitmap/descriptor
mismatch before VM work, and the protected-payload eight-call 4,096-page
ceiling. The ceiling proves that selection and reclamation do not access
payload pages.

The final repository gates and raw benchmark/footprint evidence are recorded in
[`benchmark-results/2026-08-25-retention-policy-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-retention-policy-wsl2-aarch64.txt).

## Next boundary

The explicit allocation-runtime composition is now documented in
[runtime-reclamation.md](runtime-reclamation.md), and the initial retained,
committed, RSS, refault, and huge-page-hole measurements are in
[retention-workloads.md](../experiments/retention-workloads.md). They support
the existing whole-chunk priority but do not select a default. Initial reuse
delay, eight-cycle churn, and delayed huge-page collapse are now measured in
[retention-delay.md](../experiments/retention-delay.md). The complete owner
ceiling is measured in
[retention-ceiling.md](../experiments/retention-ceiling.md): every retained
chunk preserves exactly 2 MiB and saves one refill fault. A process-wide trigger
must remain nonblocking for allocator threads. Large retained-prefix shrink now
has a separate exact shared-head transaction and bounded scan policy; aggregate
scheduling still remains outside this owner policy. See
[large-retention.md](large-retention.md).

The safe mapping-scoped reclamation consequences are now measured in
[targeted-pageout.md](../experiments/targeted-pageout.md). The stateless
aggregate apportionment and no-wait coordination contract are frozen in
[node-retention-budget.md](node-retention-budget.md); its pure planner now
apportions ordinary owners and the shared medium/large pool exactly once. A
generation-tagged maintenance signal and bounded coordinator are implemented.
The experiment-only cgroup-v2 input boundary is in
[cgroup-pressure.md](../experiments/cgroup-pressure.md). Its first bounded
phase-change run proves that stale retained pages can cross `memory.high` and
that explicit exact purge removes the event. Complete transition cost,
hysteresis, reuse/refault protection, and the production OS adapter remain
separate later slices.
