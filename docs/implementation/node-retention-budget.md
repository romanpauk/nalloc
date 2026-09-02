# Aggregate node retention budget

Date: 2026-08-31

Status: Phase 6 stateless aggregate owner/shared planner, lock-free request and
report transport, conservative owner-report collection, and bounded
shared-large observation/selection/reclamation and stateless scheduling
implemented; checked process/manual invocation is implemented; owner-cache
retirement is implemented; an experiment-only Linux cgroup-v2 input model is
implemented, while production pressure adapters remain open

## Boundary

The implemented planner turns a caller-supplied node retained-page limit into
independent owner policies and one shared medium/large retained-page limit
without adding allocation/free-path writes or making one allocator thread wait
for another.
It composes the existing exact owner statistics, eight-byte
`nalloc_retention_policy`, checked quiescent-owner hook, and bounded shared
selector. It does not replace any of those mechanisms.

The production ceilings are:

```text
owner registry slots per node       4,095
ordinary pages per owner            4,096
aggregate ordinary-page ceiling     16,773,120 pages
shared medium/large page ceiling    536,870,912 pages
combined retained-page ceiling     553,644,032 pages
combined bytes at 4 KiB/page             2.06 TiB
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
    node maintenance request/report fields live on isolated shared cold lines;
    owner-local arenas remain mutated only by their owner/adopter

input dimensions and production ceilings:
    two bounded linear scans of at most 4,095 registry slots plus O(1) shared;
    at most 4,096 retained pages per owner;
    at most 536,870,912 shared retained pages;
    no nested owner scans or pointer collections

common-path atomics, locks, OS calls, and payload accesses:
    zero; owners observe requests only at explicit/cold safe points;
    planning and snapshots are metadata-only

worst-case time and metadata/code-size budget:
    O(owner slots) checked arithmetic and caller-owned workspace;
    owner input/output records are each eight bytes/slot;
    shared input/output use 12 and four caller-owned bytes,
    or 65,536 bytes of caller workspace at the production ceiling;
    no persistent per-owner retention record is accepted initially

publication, failure atomicity, and rollback owner:
    planner validates and proves arithmetic bounds before writing output;
    a level-triggered node request is advisory;
    each exact owner transaction retains its current quarantine semantics;
    skipped/busy owners and partial results are resampled, never waited on

focused correctness, scaling, assembly, and footprint evidence:
    planner has independent owner/shared apportionment model,
    permutation/combined-ceiling tests, 4,095-owner/shared benchmark,
    and complete archive/text accounting;
    coordination transport has request/report races and a no-wait paused-owner test;
    future composition adds planner-to-owner/shared end-to-end evidence
```

## Planner input and output

The pure planner consumes a registry-slot-indexed array of caller-owned owner
records containing only:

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

One separate 12-byte `nalloc_shared_retention` record carries 32-bit current
and protected counts plus the same canonical eligibility bit. It is distinct
because the complete G16 extent partition exceeds the 16-bit owner ceiling.
The shared pages are counted once per node, never once per observing owner. An
ineligible shared pool is charged at its complete observed count just like an
ineligible owner.

For every eligible owner the output is an ordinary
`nalloc_retention_policy`. Minimum run, maximum pages per pass, and maximum runs
per pass come from the node's configured cold policy. The planner selects only
`retained_page_limit`; the existing owner selector continues to prefer complete
chunks and owns exact VM work.

The additional 32-bit shared output is a retained-page limit, matching the
meaning of each owner policy target. The coordinator computes
`max(0, observed shared pages - shared retained-page limit)` and uses that
excess as `nalloc_extent_retention_policy.page_goal`; scan and call bounds remain
separate caller policy. A zero excess suppresses the shared pass because a
canonical extent-retention page goal is nonzero. The planner does not scan shared
metadata or perform VM work.

The production API is:

```c
bool nalloc_node_retention_plan(
    const nalloc_owner_retention *owners,
    uint16_t owner_count,
    const nalloc_shared_retention *shared,
    uint64_t retained_page_limit,
    const nalloc_retention_policy *policy,
    nalloc_retention_policy *owner_policies,
    uint32_t *shared_retained_page_limit,
    uint64_t *budget_shortfall_pages);
```

`nalloc_owner_retention` is exactly eight bytes and
`nalloc_shared_retention` is exactly 12 bytes. The input `policy` supplies
only the existing per-pass bounds and must have a zero retained-page target;
the planner replaces that field in every output. An ineligible owner receives
its current retained count as its target, making the output policy a no-op even
if a caller mistakenly attempts it. Its pages still reduce the budget available
to eligible participants. The shared output follows the same rule.

## Linear apportionment

Let `B` be the node retained-page limit, `F` retained pages in all ineligible
participants, `R_i` current retained pages for eligible participant `i`, and
`P_i` its protected floor. Participants are the stable owner-slot sequence
followed by the one shared pool.

```text
Q = min(sum(R_i), max(0, B - F))
P = sum(P_i)
```

If `P > Q`, targets remain at the protected floors and the plan reports the
exact shortfall. A stronger pressure policy may resubmit with smaller floors;
the mechanism never silently violates them. Otherwise it distributes
`Q - P` across each participant's reclaimable surplus `R_i - P_i`.

Distribution uses cumulative proportional apportionment in stable registry
slot order followed by the shared pool:

```text
share_i = floor(distributable * cumulative_surplus_i / total_surplus)
        - floor(distributable * previous_cumulative / total_surplus)
target_i = P_i + share_i
```

This is deterministic, allocation-free, exactly accounts for the distributable
budget, and requires two linear owner scans without sorting or quadratic
remainder distribution. Assigning the final cumulative share to the shared
pool makes integer rounding explicit. The maximum product is below `2^59` at
current ceilings, but the implementation still uses checked multiplication so
future geometry cannot silently invalidate it.

Actual retained pages may finish above a soft target because the existing
owner policy preserves an entire retained chunk rather than splitting it for a
subchunk excess, or because per-pass work is bounded. Results are aggregated
and a later pass replans from fresh snapshots; no growing-prefix retry occurs in
one call.

The implementation validates the complete input and checks the maximum
`distributable * total_surplus` product before writing output. This first pass
therefore makes the second pass infallible: it may use the proved-bounded
cumulative product while filling policies. Invalid input leaves the owner
policies, shared page limit, and shortfall unchanged. The exact reported node
shortfall is:

```text
max(0, ineligible retained pages + protected floors - node limit)
```

No persistent allocator metadata is added. At the 4,095-owner ceiling, the
caller may supply 32,760 bytes of owner observations, 32,760 bytes of output
policies, a 12-byte shared observation, and a four-byte shared output: exactly
65,536 bytes. The planner performs exactly two linear owner scans plus constant
shared work, allocates nothing, uses no atomics or OS calls, and accesses no
payload or allocator metadata.

## Verification and cost

Focused GoogleTests cover empty, single/equal, owner/shared ineligible,
protected-floor, stable shared rounding, permutation, invalid/failure-atomic,
deterministic randomized, full 4,095-owner, and combined 553,644,032-page
cases. The randomized test compares the cumulative multiplication
implementation with an independent repeated-addition owner/shared model.

Seven-repetition Release medians on the WSL2 AArch64 development host are:

| Shape/compiler | 1 owner | 64 owners | 1,024 owners | 4,095 owners |
|---|---:|---:|---:|---:|
| all eligible/GCC 16.2 | 5.76 ns | 107 ns | 1.68 us | 6.82 us |
| mixed/GCC 16.2 | 5.53 ns | 107 ns | 1.73 us | 6.88 us |
| complete shared/GCC 16.2 | 5.47 ns | 109 ns | 1.70 us | 6.88 us |
| all eligible/Clang 22.1 | 5.94 ns | 105 ns | 1.67 us | 6.40 us |
| mixed/Clang 22.1 | 5.57 ns | 101 ns | 1.61 us | 6.36 us |
| complete shared/Clang 22.1 | 5.62 ns | 106 ns | 1.59 us | 6.34 us |

The complete cold function is 744 bytes of GCC `.text` plus 80 bytes of unwind
data, and 700 plus 88 bytes with Clang 22.1. Relative to the immediately
preceding ordinary-only checkpoint, shared apportionment adds 204 GCC text
bytes and 200 Clang text plus eight unwind bytes. Because no public allocation
path references the planner yet, section garbage collection leaves the preload
DSOs unchanged relative to the preceding exact shared-retention checkpoint.
Raw commands and environment are in
[`2026-08-30-node-retention-planner-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-node-retention-planner-wsl2-aarch64.txt).

## Lock-free coordination transport

A coordinator cannot call the owner hook on an actively mutating thread. The
implemented transport is cooperative and level-triggered:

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

The representation uses one 64-byte node request line plus two words in each
existing 64-byte cold registry record. A report request is an O(1) global
publication and does not touch owner records. A reclaim request publishes one
page limit per slot, tagged with the observed owner-token generation. Each
owner publishes one report word tagged with both owner-token and request
generation. Late reports and reused slots therefore cannot satisfy a later
request. Release/acquire publication prevents owners from combining global and
per-owner words from different requests; owners never retry or wait.

No separate bitmap or pointer queue is needed. The cost is 16 bytes of former
padding in every already fixed-size registry record and one node line that fits
the existing node-pool page rounding. All mutations are cold and separate from
owner allocation state. Detailed layout, races, progress limits, benchmarks,
and assembly are in [node-maintenance.md](node-maintenance.md).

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
The allocation-free snapshot/delta model and Linux child-command probe in
[cgroup-pressure.md](../experiments/cgroup-pressure.md) establish that input
boundary. The current host is unbounded and its cgroup hierarchy is read-only,
so it supplies capability evidence but no default threshold.

## Next implementation slice

The [bounded node coordinator](node-reclamation.md) now converts a stable report
generation into this planner's owner array, observes the shared pool exactly
once, plans and publishes the next reclaim generation, invokes at most one
bounded shared pass, collects reclaim outcomes, and requires a fresh report
sample before completion. A missing, transitioning, corrupt, or reused live
record is charged at the complete owner capacity and marked ineligible rather
than awaited. A paused owner continues to reduce only reclamation progress,
never allocation or another owner.

This planner does not govern the unified variable-slot containers used by both
medium and large allocations. Their separate exact mechanism is now
implemented: it claims one known `AVAILABLE` extent, excludes activation,
decommits the external-head physical prefix, and either publishes fresh state
or quarantines the retained claim after VM uncertainty. It has independent
failure/protected-payload tests and benchmarks in
[page-slot.md](page-slot.md).

Shared-large policy now has an independent bounded pass. It excludes extent classes
larger than a hard page goal, scans the remaining pool in descending size order
with a caller-owned cursor, and calls the exact transaction under scan/page/call
limits. A concurrently claimed extent is skipped without waiting, and the
16-byte report returns exact progress. See
[extent-retention.md](extent-retention.md).

The planner and scheduler compose through caller-owned arrays and the existing
request generation, without a persistent coordinator object. The checked
single-node process wrapper and non-waiting Linux manual entry point now invoke
them; see [process-reclamation.md](process-reclamation.md). Owner-cache
retirement is also implemented. Default limits, elapsed-time cadence,
multi-node publication, and production pressure classification remain separate
policy and must never make an allocator or reclaimer wait.
