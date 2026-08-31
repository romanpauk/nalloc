# Node maintenance request and report transport

Date: 2026-08-31

Status: Phase 6 lock-free request/report transport and owner allocation-
transition safe point implemented; conservative coordinator collection is
implemented; bounded owner/shared scheduling is implemented; process
invocation and requested owner-cache retirement are implemented; pressure
adapters remain open

## Boundary and vocabulary

Node maintenance is the cold transport between one node coordinator and the
owners registered on that node. It does not choose retention limits, inspect
allocation state, reclaim pages, schedule a thread, or call the OS. The
stateless [node retention planner](node-retention-budget.md) owns limit
calculation; the ordinary and shared retention mechanisms own exact metadata
and VM mutation.

A **request** is one generation-tagged node-wide instruction. A **report** is
one token- and request-generation-tagged owner observation or reclamation
outcome. A reclaim request also publishes one retained-page limit for each
registry slot that referred to a valid owner token during publication. That
limit is part of the request, not a separate work-queue mechanism.

The transport has two request kinds:

- `REPORT`: observe retained ordinary pages and publish `OK`; publication is
  O(1) and does not write an owner record.
- `RECLAIM`: apply the supplied owner policy and publish its outcome;
  publication is O(owner slots) because every page limit is bound to the owner
  token generation observed in that slot.

The allocator invokes either request only after prepared allocation state is
exhausted and control has already entered the common out-of-line regime
transition. Ordinary allocation, local free, and remote free remain unchanged.
The immutable small-runtime context stores the already-resolved maintenance
record so the transition pays one relaxed request-word load and branch when no
request exists; it does not resolve the node pool or inspect an owner record.

## Change contract

```text
mechanism and policy owner:
    node maintenance owns request/report publication and conservative collection;
    coordinator owns request kind, limits, completion, and scheduling;
    retention planner and exact reclaim mechanisms retain their policy/mechanism roles

mutation and cache-line ownership:
    one coordinator writes the node request and per-owner page limits;
    one stable owner token writes its registry record's report;
    all fields are cold metadata outside owner-local allocation lines

input dimensions and production ceilings:
    at most 4,095 registry slots and 4,096 ordinary pages per owner;
    553,644,032 node pages and 536,870,912 shared pages;
    28-bit request and 20-bit owner-token generations never wrap

common-path atomics, locks, OS calls, and payload accesses:
    zero allocation/free-path work;
    maintenance uses lock-free 64-bit atomics, no lock, wait, OS call, or payload access

worst-case time and metadata/code-size budget:
    report publish/read/report are O(1);
    reclaim publication and coordinator collection are O(owner slots), never nested;
    one 64-byte node line and 16 bytes reused in each existing 64-byte registry line

publication, failure atomicity, and rollback owner:
    coordinator validates caller input before publishing PUBLISHING;
    the remaining bounded atomic publication cannot fail and needs no rollback;
    invalid/exhausted input leaves the request and output generation unchanged

focused correctness, scaling, assembly, and footprint evidence:
    token reuse, late/missing/contradictory reports, paused owners, publication races,
    generation exhaustion, corruption, 4,095-slot publication, TSan, Release scaling,
    GCC/Clang assembly, object text, DSO text, and layout assertions
```

## Out-of-band layout

The guarded node-pool mapping contributes one cache-line-isolated record:

| Byte | Atomic word | Writer |
|---:|---|---|
| 0 | request kind, generation, node retained-page limit | coordinator |
| 8 | common owner policy bounds | coordinator |
| 16 | shared retained-page limit | coordinator |
| 24--63 | canonical zero padding | none |

The existing global guarded registry record remains exactly 64 bytes:

| Byte | Atomic word | Writer |
|---:|---|---|
| 0 | registry lifecycle and owner token | lifecycle transaction |
| 8 | token generation and owner retained-page limit | coordinator |
| 16 | owner report | stable owner token |
| 24--63 | canonical zero padding | none |

The two maintenance words consume 16 bytes of former registry padding. At the
4,095-slot ceiling they account for 65,520 bytes inside the already allocated
262,080-byte registry plane; the record and plane do not grow. The 64-byte node
record consumes the previous node-prefix page-rounding slack, so both the G1
and G16 guarded node reservations retain their existing committed and reserved
sizes. All records survive payload decommit and no bookkeeping operation reads
or writes payload.

Caller-owned snapshots are 32 bytes per request and eight bytes per report.
Compile-time assertions fix all sizes, alignments, and registry offsets.

The three packed atomic formats are explicit integers, not native object
serialization:

```text
node request
    bits  0..29  node retained-page limit
    bits 30..31  NONE / PUBLISHING / REPORT / RECLAIM
    bits 32..59  request generation
    bits 60..63  zero

owner page limit
    bits  0..12  owner retained-page limit
    bits 13..32  owner-token generation
    bits 33..63  zero

owner report
    bits  0..12  observed retained pages
    bits 13..15  nalloc_retention_outcome
    bits 16..35  owner-token generation
    bits 36..63  request generation
```

The 28-bit request generation saturates at 268,435,455 and never wraps. At one
request per minute that is more than 510 years; an unbounded explicit-purge
loop can reach the ceiling sooner and receives `GENERATION_EXHAUSTED` without
mutation. Reusing a generation would be incorrect because a paused owner could
otherwise publish an old report after wrap.

## Publication and consumption

Every publication validates the complete node limit, shared limit, common
policy, owner count, and all per-owner policies before its first mutation. The
single coordinator then:

1. release-publishes `PUBLISHING` with the next generation;
2. release-publishes the common owner policy and shared limit;
3. for `RECLAIM` only, scans at most 4,095 records and release-publishes each
   page limit with the owner-token generation observed in that slot;
4. release-publishes the final request kind and node limit.

An unavailable, transitioning, invalid, or concurrently reused slot receives
no usable page limit. Publication never waits or retries it. A newly activated
owner can answer an outstanding `REPORT`, because that request has no
slot-specific limit. It cannot consume a reclaim limit published for an older
token generation.

At one cold owner safe point, the owner acquire-loads the node request and
validates its stable owner token. A matching existing report suppresses repeat
work. `REPORT` then returns its complete request snapshot immediately.
`RECLAIM` additionally acquire-loads its page limit, the common policy, and the
shared limit, followed by a second acquire-load of the node request. A changed
request produces `NO_REQUEST`; there is no retry loop.

The allocation-runtime owner boundary then performs exactly one of two
metadata-only operations:

- `REPORT` validates and counts retained descriptors in the owner's bounded
  eight-chunk arena without VM work;
- `RECLAIM` invokes the existing exact owner retention policy once.

It publishes pages remaining, computed as observed retained pages minus pages
successfully reclaimed. A quarantined VM attempt therefore continues to charge
the uncertain range as retained; a structurally invalid scan publishes no
possibly understated report. The optional caller output is written only after
the report release-store succeeds.

Before either observation operation, the registered owner first consumes its
complete allocation state: it walks only its live variable-container chain,
drains external slab remote-return words, and retires at most one proved-empty
slab per class. This owner-exclusive transition is described in
[owner-cache-retirement.md](owner-cache-retirement.md). It adds no transport
field or repeated-path check; the request that selected this boundary is also
the explicit signal ending the prior prepared epoch.

The allocation transition is already inside a trusted registered-owner epoch.
It reconstructs the registry address from the compact token and established
geometry instead of revalidating the runtime, thread, or node pool. The request
reader still validates the atomic request/token protocol, and both observation
and reclaim validate the complete arena before mutation. The requested branch
is separately cold-outlined so its argument preservation does not enlarge the
no-request stack frame.

The relaxed transition check is only a hint. It establishes no publication
edge and may defer work to a later transition. A true hint always enters the
existing acquire protocol before reading policy or mutating metadata. This is
why the hint needs neither acquire ordering nor a retry loop.

The release/acquire operations across separate words are deliberate. If the
owner observes any word written for a newer publication, that acquire observes
the preceding `PUBLISHING` release. Atomic write/read coherence then prevents
the second request load from accepting the older final request. If the first
request load observes the new final release, all preceding policy and limit
writes are visible. Thus an owner cannot combine request generations without
putting a request generation in every word.

The stable owner release-stores one complete report word. The coordinator
acquire-loads it and accepts it only when both request and owner-token
generations match. Repeating the exact report is idempotent; a contradictory
report for the same two generations is invalid. Registry activation clears the
page-limit and report words while the record is `INITIALIZING`, then
release-publishes `ACTIVE`; an acquire observer of `ACTIVE` therefore sees the
cleared words.

Completion release-stores `NONE` for one exact request generation. It does not
wait for reports. A late report stays tagged with the old generation and cannot
satisfy a later request. A coordinator may publish a newer generation while an
owner is paused; the paused owner cannot delay allocation or another request.
If the sole coordinator itself pauses after `PUBLISHING`, owners skip the
intermediate request and allocator work continues. Maintenance remains pending
until that coordinator resumes; there is deliberately no competing-publisher
recovery protocol in this checkpoint.

## Coordinator collection

`nalloc_node_maintenance_collect_owner_reports` converts one still-published
`REPORT` or `RECLAIM` generation directly into the existing eight-byte,
registry-slot-indexed `nalloc_owner_retention` planner input. There is no
persistent coordinator object. The caller supplies at most 32,760 bytes of
observation workspace at the 4,095-slot ceiling, which the planner already
required.

The pass validates the request kind and generation once, then inspects each
registry record once:

- a stable active token with a matching `OK` report contributes its reported
  retained pages and is eligible;
- a reclaim-generation `NO_WORK` or `PARTIAL` report contributes its exact
  remaining pages and remains eligible;
- a reclaim-generation `QUARANTINED` report contributes its exact remaining
  pages as fully protected and ineligible;
- a stable abandoned token with a matching report contributes the same pages
  but remains ineligible until adoption;
- a stable uninitialized or available slot contributes zero;
- a missing report, transition, quarantine, corrupt report/control word, wrong
  slot token, or concurrent token reuse contributes the complete 4,096-page
  owner ceiling and is ineligible.

Each populated record starts with a zero protected floor. A pressure or heat
policy may raise that floor in caller workspace before invoking the planner,
but collection does not invent time or temperature policy.

The collector acquire-loads a lifecycle snapshot, then directly acquire-loads
the report using the token generation already established by that snapshot.
It does not call the defensive single-report API and repeat the same token and
record validation. One final acquire lifecycle snapshot must equal the first
before a matching report or empty slot is accepted. Any mismatch takes the
conservative case. There is no retry, atomic store, payload access, OS work, or
wait. The sole-coordinator contract keeps the request generation stable during
the pass; allocator lifecycle changes merely make individual observations
conservative or stale until the next level-triggered sample.

An end-to-end focused test publishes `REPORT`, collects two owners, invokes the
existing node planner with one shared observation, publishes `RECLAIM`, and
verifies both token-bound owner limits. A missing or paused owner is therefore
charged rather than awaited and receives a no-op full-capacity target.
The [bounded node coordinator](node-reclamation.md) now composes this transport
without adding persistent state.

The shared observation is supplied by one independent bounded scan of the
large-head atomic state/count words. It adds no node transport field and does
not make every owner report the same shared pool. The coordinator converts its
eight-byte result into the planner's one 12-byte shared participant, with
quarantined or transitional pages as the protected floor. Shared measurement
therefore stays out of owner cache lines and is counted exactly once.

## Verification and cost

The transport's eighteen focused GoogleTests cover layout and lock-free atomics,
report and reclaim lifecycles, activation after report publication, paused owners, slot
reuse, 64 concurrent reports, 10,000 concurrent publications, invalid
failure-atomic input, coordinator snapshots, bounded reclaim outcomes,
conservative missing/corrupt/abandoned collection,
planner/reclaim composition, generation exhaustion, and full 4,095-slot
publication and collection. Node-pool and registry tests cover initialization
and guarded mapping composition.
Owner integration additionally covers no-request output stability, automatic
reporting before refill, and exact retained-page decommit/reporting while the
target payload is inaccessible. The complete 484-test development suite and 35
focused ASan+UBSan planner/transport/coordinator tests pass. The four directly
shared coordinator, transport, and extent tests pass under TSan.
Dependency-aware clang-tidy,
clang-format, dependency-free GCC Release, and MinGW Windows x64 builds also
pass.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| publish report request | 6.70 ns | 5.17 ns |
| publish reclaim, 1 owner | 18.2 ns | 13.6 ns |
| publish reclaim, 64 owners | 801 ns | 677 ns |
| publish reclaim, 1,024 owners | 12.77 us | 10.81 us |
| publish reclaim, 4,095 owners | 51.27 us | 41.54 us |
| owner reads report request | 11.3 ns | 5.54 ns |
| owner reads reclaim request | 13.4 ns | 7.46 ns |
| owner publishes report | 9.31 ns | 6.25 ns |
| coordinator reads report | 7.28 ns | 3.40 ns |

The new bounded collection pass has these seven-repetition Release median CPU
times:

| Reports / compiler | 1 owner | 64 owners | 1,024 owners | 4,095 owners |
|---|---:|---:|---:|---:|
| complete / GCC | 18.4 ns | 1.084 us | 17.427 us | 70.604 us |
| 25% missing / GCC | 10.5 ns | 0.977 us | 15.653 us | 63.106 us |
| complete / Clang | 7.17 ns | 0.299 us | 4.594 us | 18.367 us |
| 25% missing / Clang | 5.10 ns | 0.255 us | 4.589 us | 16.955 us |

Missing reports take the shorter conservative branch. The complete ceiling
processes about 58.0 million owner records/second with GCC and 223.0 million
with Clang on this host. The first draft redundantly called the defensive
single-report reader after establishing the same token epoch; removing that
duplication reduced the quick GCC ceiling median from 116.9 to the accepted
70.6 microseconds.

With one described ordinary chunk and no retained pages, the complete
production owner `REPORT` boundary takes 1.46/1.71 microseconds with GCC/Clang.
That includes compact-token registry arithmetic, acquire request/report reads,
the arena metadata scan, and release report publication. Coordinator
publication and completion are paused outside the timed region.

The first measured draft wrote one empty owner word for every report request;
its 4,095-owner publication cost 44.74 microseconds. Removing that unnecessary
scan makes report publication O(1) and admits owners activated after
publication.

The complete maintenance object now contains 3,700/3,960 bytes of GCC/Clang
executable sections plus 592/832 bytes of unwind data after adding the
coordinator snapshot and generalized reclaim collection. Release section garbage
collection retains only the node-pool-reachable initialization/canonical
subset in the preload DSO at this checkpoint: DSO `.text` grows by 128 GCC
bytes and 64 Clang bytes, while `.tbss` and `.bss` remain unchanged. Existing
allocation and free symbols are unchanged. Raw commands, variability,
footprint, and assembly notes are in
[`2026-08-30-node-maintenance-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-node-maintenance-wsl2-aarch64.txt).

Connecting owner consumption to the production transition retains previously
section-collected transport and exact-reclamation code: DSO `.text` becomes
70,844/75,980 bytes, a 4,352/5,344-byte GCC/Clang increase over that transport
checkpoint. Preload TLS, BSS, and public malloc/free symbol sizes remain
unchanged. The no-request slow dispatch grows by only 32/36 bytes to 148/140
bytes; the requested branch is separately cold-outlined so it does not spill
allocation arguments. Complete commands and section accounting are in
[`2026-08-30-owner-maintenance-safe-point-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-owner-maintenance-safe-point-wsl2-aarch64.txt).

Collection adds no metadata. It adds 512/624 GCC/Clang executable bytes and
56/128 unwind bytes to the reusable core object. It was not reachable from the
preload ABI at this transport checkpoint, so section garbage collection left
both DSOs, public malloc/free symbols, TLS, and BSS unchanged. The later manual
entry point accounts the complete linked graph separately. Raw scaling,
variability, assembly, and footprint evidence are in
[`2026-08-31-node-report-collection-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-node-report-collection-wsl2-aarch64.txt).

## Next boundary

Owner report collection, planner invocation, reclaim publication, shared
observation/reclamation, bounded outcome collection, and fresh resampling now
compose through [one stateless coordinator step](node-reclamation.md). Normal
allocation/free paths remain unchanged and paused owners are never awaited.
The checked process wrapper and non-waiting Linux manual entry point now invoke
that composition; see [process-reclamation.md](process-reclamation.md).
Requested owner-cache retirement before observation is also implemented.
Default targets, cadence, multi-node publication, and platform pressure
classification remain later replaceable policy adapters.
