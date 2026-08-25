# Stable-domain owner recovery

Status: implemented recovery, guarded manifest/registry resolution, node
integration, returned-run reconciliation, and medium-aware reaping, 2026-08-25

This slice connects the owner registry, owned-chunk manifest, abandoned-domain
set, guarded metadata plane, and owner-local page arena into a cold recovery
transaction. It revives an abandoned ownership domain under its original
compact token. It now drains and reconciles one acquire-detached returned-run
chain through the guarded production run plane. Manifest publication and
resolution now use the guarded production plane rather than injected storage.
Range-aware entry points map a node-local record array and abandoned bitmap
onto nonzero global token/manifest slots; the small-slab reaper consumes them in
[abandoned-slab.md](abandoned-slab.md).

## Contract and boundary

The owner token names a stable domain, not an OS thread. Before abandonment the
old executing thread must be quiescent: it no longer allocates or mutates the
domain's arena. The recovery mechanism owns manifest publication, registry
state changes, discovery signaling, restoration, external-state validation,
rollback signaling, returned-run reconciliation, exact-domain quarantine, and
reactivation.

No payload memory is dereferenced. Returned-run reconciliation reconstructs a
payload address only for checked offset/alignment arithmetic; all allocator
state remains compact IDs, ordinary private arena words, or explicitly shared
external metadata. Local allocation/free and small remote-free paths do not
call this module and acquire no new atomic, lock, VM operation, or branch.

The production ceilings are fixed:

- at most 4,095 owner registry records;
- 4,096 abandoned-set bits in 64 groups;
- at most eight chunks in one owner-local arena;
- at most 512 descriptor records checked for each described chunk.

The first three searches are caller-bounded or fixed-size. Canonical validation
of each described chunk scans its 512 descriptors, so recovery is bounded but
not constant with respect to the number of described chunks. This is cold
thread-lifecycle work, not allocation-path work.

## Abandon transaction

The already-quiescent owner performs:

1. validate the arena owner and exact external arena state;
2. lazily prepare the guarded manifest page through its commit hierarchy;
3. publish all eight ordinary manifest words, including the zero tail;
4. release-transition the registry from `ACTIVE` to `ABANDONED`;
5. release-OR its idempotent abandoned-set bit.

The registry publication makes the ordinary manifest visible. The set is only
an advisory level signal: if its publication is interrupted or rejected after
registry abandonment, bounded direct registry scanning can still discover the
domain. The API reports `UNSIGNALED` so policy can account for this recoverable
interval. No rollback may reactivate a thread that has already declared itself
quiescent. A skipped, failed, or quarantined manifest preparation happens
before registry abandonment and reports `METADATA_UNAVAILABLE`; the active
domain remains unchanged.

## Adopt transaction

Selection consumes a hint or performs the caller-budgeted direct scan, then one
winner acquire-release transitions the exact token from `ABANDONED` to
`ADOPTING`. That adopter:

1. arithmetically resolves the ready immutable slot manifest and restores a
   private candidate arena;
2. checks commitment from the always-accessible root downward before reading
   any referenced lifecycle, chunk, or descriptor page;
3. validates exact `OWNED` lifecycle stamps, page bitmaps, and every descriptor
   in chunks marked described;
4. acquire-detaches one returned-run chain and reconciles its external records,
   descriptors, and owner-local page bits;
5. release-publishes registry `ACTIVE` under the unchanged token;
6. copies the candidate and token to caller outputs.

Outputs remain untouched until step 5 succeeds. The chunk lifecycle stays
`OWNED`; recovery does not execute per-chunk ownership transitions. Live slab
descriptors and run heads therefore keep routing remote work to the same token,
and restored page bitmaps still reserve remotely returned runs. Reactivation
before draining those returns cannot reallocate their pages. Recovery now
drains one snapshot before reactivation; a concurrent later publication remains
queued for the active owner.

`nalloc_metadata_page_is_ready` is a reusable non-mutating preflight. Checked
geometry derives the root and state records. It acquire-reads the bootstrap-
resident root first and dereferences the state page only after root
`COMMITTED`; it reports ready only after the target state is also `COMMITTED`.
It neither commits nor repairs metadata during recovery.

## Rejection, progress, and memory order

Malformed manifests, uncommitted referenced metadata, and external-state
mismatches reject the candidate. The adopter restores the exact registry entry
to `ABANDONED` and republishes its level bit. Thus failure neither publishes a
partial arena nor loses discoverability.

After returned-run detachment, malformed cleanup ownership cannot safely use
that rollback. Recovery instead publishes terminal registry `QUARANTINED` for
the exact token. Existing publisher leases can release from that state; new
leases reject it. The detailed two-pass protocol, 2,048-entry ceiling, and
failure boundary are recorded in [returned-run.md](returned-run.md).

Registry transitions can transiently fail when remote publication changes the
lease count between load and CAS. Recovery retries while the exact token and
expected state remain. A paused publisher does not block this loop because a
static lease count can be preserved by the next CAS; continuing interference
is system-wide publication progress. The loop is lock-free, not wait-free. It
does not poll a state whose completion belongs to a paused owner. An unexpected
token/state change is reported as `STRANDED` rather than mutating uncertain
state.

Publication order is:

```text
ordinary manifest writes
  -> release registry ABANDONED
  -> acquire adopter CAS
  -> ordinary candidate reads
  -> release registry ACTIVE
```

Root and target commit-state acquire observations separately authorize access
to guarded metadata pages. Abandoned-set release RMWs publish only advisory
signals. No sequentially consistent operation is introduced.

## Verification and measured cost

Nine focused GoogleTests cover an exact described two-chunk handoff, the full
eight-chunk production ceiling, recovery by direct scan when signaling is
missing, a paused remote publication lease, corrupt-manifest rejection and
rollback, rejection of an uncommitted forged chunk before dereference, and
invalid/empty output stability, plus successful returned-run reconciliation and
exact-domain corrupt-chain quarantine. Current complete-suite results are
recorded in [returned-run.md](returned-run.md).

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Stable-domain handoff | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| one owned chunk, no descriptors | 193 ns | 164 ns |
| one owned chunk, one live descriptor | 1,746 ns | 1,710 ns |

The described case pays the deliberate full 512-descriptor canonical scan at
both abandonment and adoption. A later validation summary may reduce this
thread-lifecycle cost, but only if it preserves exactness without adding shared
hot-path writes.

Relative to the guarded-run checkpoint, production manifest resolution adds
31/25 ns in the undescribed GCC/Clang case and 32/18 ns in the described case.
Production guarded manifest and returned-run resolution costs are recorded in
[manifest-plane.md](manifest-plane.md) and [run-plane.md](run-plane.md).

The original recovery checkpoint's object and archive sizes remain below; the
current integration footprint is recorded in [returned-run.md](returned-run.md).
The code remains cold/out of line and adds no payload or VM access.

Raw commands, variability, object sizes, and assembly notes are in
[`benchmark-results/2026-08-25-manifest-plane-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-manifest-plane-wsl2-aarch64.txt).

## Next boundary

Guarded manifest placement is complete in
[manifest-plane.md](manifest-plane.md), and guarded registry placement is
complete in [registry-plane.md](registry-plane.md). The production
[node pool](node-pool.md) now owns the registry slot pool, abandoned set, claim
directory, and claim groups and prepares its complete registry range.
[Production owner-domain registration](owner-domain.md) now replaces fixture
records for fresh activation and final close. The Phase 3 small allocator can
consume the recovered or freshly registered 80-byte arena through the same
owner-local representation. Phase 4 and Phase 5 use that representation only
for exclusive reaper maintenance and never allocate from a recovered live slab
or medium run. The complete composition is recorded in
[abandoned-medium.md](abandoned-medium.md).
