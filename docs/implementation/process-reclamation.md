# Explicit process reclamation

Date: 2026-08-31

Status: Phase 6 checked process composition and Linux manual purge entry point
implemented; requested owner-cache retirement implemented; automatic targets,
pressure adapters, and multi-node publication remain open

## Boundary

The process composition now resolves its already-published node and advances
the existing stateless coordinator without constructing another registry:

```c
nalloc_node_maintenance_status nalloc_process_reclamation_step(
    const nalloc_process_runtime *runtime,
    const nalloc_node_reclamation_policy *policy,
    nalloc_owner_retention *owner_observations,
    nalloc_retention_policy *owner_policies,
    nalloc_large_retention_cursor *shared_cursor,
    nalloc_node_reclamation_report *report);
```

The checked call validates the 960-byte process root, resolves the separately
mapped node components, and passes the node's immutable registry range to
[`nalloc_node_reclamation_step`](node-reclamation.md). The current process
bootstrap publishes exactly one node pool spanning all 4,095 registry slots.
It does not pretend to enumerate NUMA nodes that do not exist yet. A future
process node table can invoke the same node step once per published entry while
retaining one cursor per node.

The caller owns two eight-byte arrays per registry slot, one four-byte shared
cursor, and one 48-byte report. At the current ceiling the arrays occupy exactly
65,520 bytes. They are scratch, not allocator metadata, and need not persist.
Only the cursor persists across calls so bounded descending shared scans do not
restart at the largest extent on every pass.

The Linux DSO exposes:

```c
int nalloc_purge(void);
```

It uses a hard zero-page process target, complete 4,096-page/eight-run owner
budgets, and complete generated-range shared bounds. One call advances exactly
one node request transition and returns `NALLOC_PURGE_COMPLETE`,
`NALLOC_PURGE_PENDING`, `NALLOC_PURGE_BUSY`, `NALLOC_PURGE_UNAVAILABLE`, or
`NALLOC_PURGE_FAILED`. It never bootstraps a process or registers a thread.
When its calling thread is already registered, it services the newly published
owner request once before returning. Other owners respond at later exhausted-
allocation safe points. The caller repeats the explicit call if it wants to
advance a pending generation.

This is deliberately cooperative. A paused or absent owner is charged at the
existing conservative 4,096-page bound and is never awaited. The manual call
cannot force every live thread through cache retirement. Its registered calling
owner, if any, services the request immediately: it reconciles its complete
variable-container chain, drains its external remote slab returns, retires
proved-empty logical units, and only then reports or reclaims ordinary retained
pages. Other owners perform the same ordering at a later exhausted-allocation
safe point. A paused owner is still conservatively charged and can therefore
keep a generation pending without blocking the caller or allocator progress.
Consequently one manual call is a bounded cooperative step, not a synchronous
promise that every logically free payload page has been released.

## Ownership and progress

The process wrapper adds no atomics. One external caller still owns the node
coordinator contract. The Linux adapter enforces that contract with one
cache-line-isolated four-byte atomic claim. It attempts the claim once and
returns `BUSY` on failure; it never spins, sleeps, or waits for the selected
caller. A stopped purge caller can defer later purge calls but cannot block
allocation, free, owner maintenance, or reuse of retained memory.

The successful compare/exchange is acquire so it consumes the prior caller's
release publication of the descending cursor and initialization byte. The
release store publishes cursor progress before another caller can win. A failed
compare/exchange is relaxed because that caller reads neither field. The cursor
and initialization byte have exactly one writer while the claim is held. No
other new atomic operation exists, and no stronger ordering is required.

The public adapter retains one 64-byte BSS line: claim, four-byte cursor,
initialization byte, and padding. Keeping them together is deliberate because
they have one cold ownership protocol. The process root, TLS, guarded metadata,
and payload layout do not grow. The two owner arrays and report live only in an
outlined claimed-call stack frame. GCC and Clang emit a 65,600-byte frame. The
public `UNAVAILABLE` and `BUSY` exits never reserve it.

## Lifecycle and failure

```text
already READY process
  -> acquire one-shot purge claim
  -> initialize shared cursor once
  -> validate process composition and resolve published node
  -> advance one NONE / REPORT / RECLAIM transition
  -> optionally service this caller's registered owner once
  -> release-publish cursor progress
```

All pointer, runtime, range, policy, and cursor validation precedes coordinator
mutation for the selected transition. The node coordinator preserves its
existing publication rule: observation and planning finish before a RECLAIM
request is published. Owner and shared exact transactions retain their existing
rollback/quarantine ownership. The public status reports terminal generation
exhaustion or invalid composition as `FAILED`; it does not conceal partial VM
work, which remains reflected in external metadata and the pending request.

`nalloc_process_runtime_release` still requires complete external quiescence.
Manual purge neither releases reservations nor changes cleanup ownership.

## Bounds and evidence

One call has the bounds of one node coordinator step:

```text
registry slots                         4,095
owner scratch                         65,520 bytes
shared observation positions          386,560 at G16 (24,004 at G1)
shared selected positions              65,535
shared exact reclaim calls                255
owner exact calls per responding owner      8
```

The process wrapper performs no nested scan over owners and shared extents; it
resolves once and delegates the existing sequential dimensions. The 64-byte
persistent line is independent of these ceilings and payload decommit cannot
remove it.

Focused tests cover real shared retained-page reclamation through a bootstrapped
process, invalid scratch/output stability, live-payload preservation, and
concurrent public callers. The subsequent owner-cache retirement extension
leaves those tests passing within the complete 496-test development suite.
Before the generated-group summary, seven-repetition Release median process
REPORT decisions were 300--331 microseconds with GCC and 252--292 microseconds
with Clang across two same-command runs on the WSL2 AArch64 host. Reusing four
bytes of group padding for a monotonic ever-searched summary reduces the GCC
median to 54.043 microseconds on a fresh process. In the small-to-medium phase
workload, a complete pre-phase explicit purge falls from about 1.285 to
0.823 milliseconds and still leaves about 3.4 MiB cleanup RSS. The raw records
retain the host-load variability and exact commands.

The checked wrapper is 148 executable bytes with either compiler. The public
entry is 112/116 GCC/Clang bytes and the outlined claimed transition is
224/232 bytes. Making the previously unreferenced coordinator/planner/shared-
retention graph reachable grows the linked DSO text aggregate by
9,267/10,603 bytes and BSS by 64 bytes. Public malloc/free symbols and TLS are
unchanged. Commands, variability, assembly, and section details are in
[`2026-08-31-process-manual-purge-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-process-manual-purge-wsl2-aarch64.txt).
The group-summary comparison is in
[`2026-08-31-large-group-summary-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-large-group-summary-comparison-wsl2-aarch64.txt).

## Next boundary

The manual invocation boundary and owner-side cache-retirement ordering are
complete for the currently published single node; see
[owner-cache-retirement.md](owner-cache-retirement.md). Default retained
targets, RSS/pressure classification, cadence, background ownership, and future
per-NUMA-node cursor storage remain later replaceable policy. Any automatic
adapter must preserve the same non-waiting owner contract and keep pressure
sampling outside repeated allocation and free.
