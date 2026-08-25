# Aggregate node retention budget

Date: 2026-08-25

Status: Phase 6 implementation contract frozen; planner, maintenance signal,
and platform pressure adapters are not implemented

## Boundary

The next coordinator must turn a caller-supplied node retained-page limit into
independent owner policies without adding allocation/free-path writes or making
one allocator thread wait for another. It composes the existing exact owner
statistics, eight-byte `nalloc_retention_policy`, and checked quiescent-owner
hook. It does not replace any of those mechanisms.

The current G1 ceilings are:

```text
owner registry slots per node       4,095
ordinary pages per owner            4,096
aggregate ordinary-page ceiling     16,773,120 pages
aggregate bytes at 4 KiB/page        63.98 GiB
```

All totals and products use checked `uint64_t` arithmetic. Owner addresses are
never stored in the plan. Stable registry-slot order and compact owner tokens
identify observations; the coordinator resolves metadata only at the existing
checked boundaries.

## Change contract

```text
mechanism and policy owner:
    pure node planner owns arithmetic apportionment;
    platform adapter owns pressure classification and configured limits;
    each owner/adopter owns its exact reclamation call

mutation and cache-line ownership:
    planner uses caller workspace only;
    future node maintenance signal lives on isolated shared cold lines;
    owner-local arenas remain mutated only by their owner/adopter

input dimensions and production ceilings:
    one bounded scan of at most 4,095 registry slots;
    at most 4,096 retained pages per owner;
    no nested owner scans or pointer collections

common-path atomics, locks, OS calls, and payload accesses:
    zero; owners observe requests only at explicit/cold safe points;
    planning and snapshots are metadata-only

worst-case time and metadata/code-size budget:
    O(owner slots) checked arithmetic and caller-owned workspace;
    proposed input and output records are each at most eight bytes/slot,
    or less than 64 KiB total at the production ceiling;
    no persistent per-owner retention record is accepted initially

publication, failure atomicity, and rollback owner:
    a level-triggered node request is advisory;
    each exact owner transaction retains its current quarantine semantics;
    skipped/busy owners and partial results are resampled, never waited on

focused correctness, scaling, assembly, and footprint evidence:
    independent apportionment model, permutation/ceiling tests, 4,095-owner
    benchmark, request/ack race tests, no-spin paused-owner test, and complete
    archive/text accounting before production integration
```

## Planner input and output

The initial pure planner should consume a registry-slot-indexed array of
caller-owned records containing only:

```text
current retained pages              0..4,096
protected retained-page floor       0..current
eligible/quiescent flag
reserved canonical bits
```

The stable array position identifies the registry slot, allowing the record to
remain eight bytes without storing a pointer or token. The coordinator retains
the generation-bearing token from its lifecycle snapshot and the checked owner
hook rejects stale slot reuse before mutation.

The protected floor is evidence supplied by replaceable policy: recent
refaults, a phase-change grace interval, an explicit application hint, or zero
under hard purge. The planner must not invent time, heat, or pressure history.
Retained pages in ineligible owners count against the node limit even though
the current pass cannot reclaim them.

For every eligible owner the output is an ordinary
`nalloc_retention_policy`. Minimum run, maximum pages per pass, and maximum runs
per pass come from the node's configured cold policy. The planner selects only
`retained_page_limit`; the existing owner selector continues to prefer complete
chunks and owns exact VM work.

## Linear apportionment

Let `B` be the node retained-page limit, `F` retained pages in ineligible
owners, `R_i` current retained pages for eligible owner `i`, and `P_i` its
protected floor.

```text
Q = min(sum(R_i), max(0, B - F))
P = sum(P_i)
```

If `P > Q`, targets remain at the protected floors and the plan reports the
exact shortfall. A stronger pressure policy may resubmit with smaller floors;
the mechanism never silently violates them. Otherwise it distributes
`Q - P` across each owner's reclaimable surplus `R_i - P_i`.

Distribution uses cumulative proportional apportionment in stable registry
slot order:

```text
share_i = floor(distributable * cumulative_surplus_i / total_surplus)
        - floor(distributable * previous_cumulative / total_surplus)
target_i = P_i + share_i
```

This is deterministic, allocation-free, exactly accounts for the distributable
budget, and requires two linear scans without sorting or quadratic remainder
distribution. The maximum product is below `2^48` at current ceilings, but the
implementation still uses checked multiplication so future geometry cannot
silently invalidate it.

Actual retained pages may finish above a soft target because the existing
owner policy preserves an entire retained chunk rather than splitting it for a
subchunk excess, or because per-pass work is bounded. Results are aggregated
and a later pass replans from fresh snapshots; no growing-prefix retry occurs in
one call.

## Lock-free coordination

A coordinator cannot call the owner hook on an actively mutating thread. The
initial protocol is cooperative and level-triggered:

1. A platform adapter or explicit purge API publishes a node limit and advances
   a maintenance generation on isolated cold shared state.
2. Owners inspect the generation only at cold safe points such as slow refill,
   explicit runtime maintenance, or thread shutdown. There is no check in every
   local allocation/free operation.
3. An owner that can quiesce drains its already-owned return state, snapshots
   retained pages, applies its current plan, and publishes a bounded result.
4. A coordinator or adopter skips an active, transitioning, or paused owner.
   It never spins for acknowledgement and never holds a lock across VM work.
5. The request remains pending while the observed aggregate exceeds its limit;
   stopped maintenance increases retained memory but cannot block allocation or
   owner progress.

The shared request/ack representation still needs a focused design. A dense
atomic bitmap is preferable to per-owner pointers or queues, but its remote
writes and owner reads must be isolated from registry control and owner-local
hot lines. Generation wrap and slot reuse must be tied to existing owner-token
generation, not an unversioned bit.

## Pressure adapters

Pressure classification remains policy outside the allocator mechanisms.
Linux candidates include delegated cgroup v2 `memory.events`, `memory.current`,
and scoped PSI notifications; host-wide `/proc/pressure/memory` is weaker and
must not be treated as node-local proof. Windows low-memory notifications need
an equivalent adapter. Polling, file parsing, and OS waits belong to a
maintenance thread or embedding runtime, never malloc/free.

The [targeted pageout experiment](../experiments/targeted-pageout.md) safely
measures reclamation consequences but is not a pressure adapter. A true
pressure gate requires a delegated memory cgroup or similarly isolated test
environment with a bounded limit, child process, timeout, and cleanup owner.

## Next implementation slice

Implement and model-test the stateless two-pass planner first. It needs no
atomic state and can be benchmarked at 1, 64, 1,024, and 4,095 owners. Only
after its output and footprint are accepted should a separate coordination
plane and platform pressure adapters be introduced.
