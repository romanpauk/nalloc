# Bounded node reclamation scheduling

Date: 2026-08-31

Status: Phase 6 owner/shared coordinator composition and checked process/manual
invocation implemented; requested owner-cache retirement implemented; default
retention targets and pressure adapters remain open

## Boundary

The coordinator is a stateless policy layer over the existing node-maintenance
transport, owner retention planner, and shared-extent mechanism:

```c
nalloc_node_maintenance_status nalloc_node_reclamation_step(
    nalloc_node_maintenance *maintenance,
    nalloc_owner_registry_record *owners,
    uint16_t first_slot,
    uint16_t owner_count,
    const nalloc_page_slot_runtime *large,
    const nalloc_node_reclamation_policy *policy,
    nalloc_owner_retention *owner_observations,
    nalloc_retention_policy *owner_policies,
    nalloc_extent_retention_cursor *shared_cursor,
    nalloc_node_reclamation_report *report);
```

It has no allocator-owned coordinator object, queue, timer, thread, or pointer
directory. The caller retains two existing eight-byte arrays per owner, one
four-byte shared scan cursor, a 24-byte policy, and a 48-byte report. At the
4,095-owner ceiling this is 65,596 caller-owned bytes. No payload, metadata
reservation, TLS, data, or BSS grows, and payload decommit cannot remove any
transport or lifecycle record.

The policy contains the 64-bit node retained-page target, the existing
owner-pass bounds with a zero planner-filled retained limit, and the existing
shared page/scan/call bounds. The shared policy's `page_goal` is a per-step
maximum; the coordinator lowers it to the planned shared excess when needed.

## One transition per call

The already published request kind is the complete scheduler state:

```text
NONE
  -> publish REPORT

REPORT
  -> collect every owner once
  -> observe the shared pool once
  -> if the fresh total meets the request target: publish NONE
  -> otherwise plan owner/shared limits
  -> publish RECLAIM
  -> invoke at most one bounded shared pass

RECLAIM
  -> collect every owner outcome once
  -> publish the next REPORT
```

The caller gives owners time between explicit calls. The step never polls an
owner, retries a lifecycle snapshot, or waits for an extent. A missing,
transitioning, corrupt, or reused live owner is charged at the complete
4,096-page owner ceiling and marked ineligible. Stable `OK`, `NO_WORK`, and
`PARTIAL` reclaim reports contribute their exact remaining pages. A
`QUARANTINED` reclaim report contributes its exact remaining count as fully
protected and ineligible. An `INVALID` report is charged at the complete
ceiling. Stable available/uninitialized slots contribute zero.

Completion is accepted only from a fresh `REPORT` sample. The `RECLAIM` stage
does not mistake potentially stale post-reclaim reports for a node-wide
snapshot; it collects them for progress accounting and immediately publishes
the next report generation. This also avoids a redundant full shared-pool scan.
The request therefore remains level-triggered until a later fresh owner/shared
sample meets the target.

The shared observation becomes exactly one planner participant. Its
transitional/quarantined prefix is the protected floor. If the planner assigns
a smaller retained limit, the difference is capped by the caller's shared page
budget and passed to one existing descending scan. That pass may perform at
most its explicit scan and exact-call limits. An allocation winner or paused
extent is skipped; exact VM uncertainty remains quarantined by the existing
transaction. A later observation charges that range as protected and does not
repeat the failed exact call.

## Ownership and memory ordering

One external coordinator calls the step and is the only node-request writer.
The transport release-publishes `PUBLISHING`, complete policy/owner limits, and
then the final request kind. Owners acquire-read a stable request at their
already-cold allocation transition and release-publish only their isolated
report word. The coordinator acquire-reads the request, report words, owner
lifecycle snapshots, and extent-head state/count publications. It never writes
owner-local arena metadata; owners invoke their exact owner-exclusive policy.
Shared extent mutation remains owned by the existing atomic pool/head
transaction.

No new atomic operation, branch, OS call, metadata access, or payload access is
added to repeated allocation, same-owner free, or remote free. The existing
slow allocation transition still pays only its relaxed maintenance hint when
no request exists. All new work is reachable solely through an explicit cold
coordinator call or the previously implemented requested owner safe point.

A stable coordinator request snapshot uses one acquire request load. RECLAIM
also acquire-loads the common policy/shared limit and verifies the request word
once; it does not retry. Existing release/acquire generation publication makes
mixed-generation policy impossible. Reports remain tagged with both request
and owner-token generations, so late work cannot satisfy the next request.

The 28-bit generation never wraps. If exhaustion prevents a required next
generation, the coordinator clears an existing REPORT/RECLAIM to terminal
`NONE` and returns `GENERATION_EXHAUSTED`; a fresh request cannot be published.
This avoids leaving every future slow allocation transition pointed at a
request that no owner can advance.

## Bounds and failure

`NONE` is O(1). `RECLAIM` is one O(owner-count) collection plus O(1) report
publication. `REPORT` performs bounded linear owner collection, summation,
two-pass planning, validation/publication, one complete shared observation,
and at most one shared reclaim pass. The growing dimensions are never nested:

```text
owner slots                 <= 4,095
shared observation positions <= 386,560 at G16
shared selected positions     <= 65,535 per pass
shared exact VM calls          <= 255 per pass
shared reclaimed pages         <= 536,870,912 per pass
node observed pages            <= 553,644,032
```

All scalar policy, pointer, range, runtime, and cursor inputs needed by a state
are validated before its first publication. REPORT observation and planning
complete before RECLAIM publication. After publication the only fallible work
is the existing shared exact pass; its returned report preserves partial
progress, and its exact transaction owns rollback or quarantine. The owner
request remains valid regardless of that shared outcome. Caller output is
written only after the transport transition succeeds, except that documented
generation exhaustion may publish terminal `NONE` and return the terminal
status with that state in the report.

## Evidence and measured cost

Focused tests cover empty completion, exact owner planning, required fresh
resampling, paused owners, real protected-payload shared decommit, injected VM
quarantine/protected shortfall, invalid failure-atomic input, generation
exhaustion, every accepted reclaim outcome, and concurrent owner publication.
All 484 development tests and 35 focused ASan+UBSan tests pass. Four directly
shared coordinator/transport/extent tests pass under TSan. clang-format and
dependency-aware clang-tidy pass.

Seven-repetition Release median manual wall times on the WSL2 AArch64 host are:

| Transition / owners | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| fresh REPORT decision / 0 | 253.156 us | 250.794 us |
| fresh REPORT decision / 64 | 256.058 us | 251.376 us |
| fresh REPORT decision / 1,024 | 279.398 us | 269.067 us |
| fresh REPORT decision / 4,095 | 364.800 us | 319.893 us |
| RECLAIM collection / 1 | 134 ns | 130 ns |
| RECLAIM collection / 64 | 918 ns | 344 ns |
| RECLAIM collection / 1,024 | 12.950 us | 3.772 us |
| RECLAIM collection / 4,095 | 52.274 us | 14.826 us |

The decision cases scan all 24,004 empty G1 shared extent positions. Nonzero
owner cases also plan and publish a zero-target reclaim request. Manual timing
brackets only the coordinator step; untimed request/report preparation is
excluded. The one-owner collection is close to the steady-clock timing floor,
so the ceiling scaling and assembly are stronger evidence for that path.

The coordinator object contributes 892/1,124 GCC/Clang executable bytes and
88/168 unwind bytes. GCC emits one function with a 288-byte frame; Clang
outlines the REPORT consumer. Across the coordinator, new coordinator request
reader, generalized collection, and cursor validator, this slice adds
1,372/1,596 executable bytes and 208/312 unwind bytes to the three affected
core objects. The allocator DSO and public malloc/free symbols were unchanged at
this mechanism checkpoint because explicit scheduling was not yet reachable
from that ABI. The later manual entry point's complete linked reachability delta
is accounted in [process-reclamation.md](process-reclamation.md).

Raw commands, variability, section accounting, and compiler versions are in
[`2026-08-31-node-reclamation-scheduling-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-node-reclamation-scheduling-wsl2-aarch64.txt).

## Next boundary

Mechanism-level node scheduling and the current single-node process/manual
invocation are complete. The adapter uses caller-stack scratch, one persistent
shared cursor, and a non-waiting claim; see
[process-reclamation.md](process-reclamation.md). Requested owner safe points
now reconcile the complete live page-container chain, drain external slab
returns, and retire proved-empty logical units before reporting ordinary
retention; see [owner-cache-retirement.md](owner-cache-retirement.md). Default
retained-page targets, elapsed-time cadence, RSS/pressure classification,
multi-node publication, and background ownership remain replaceable policy and
require workload/RSS evidence before becoming automatic.
