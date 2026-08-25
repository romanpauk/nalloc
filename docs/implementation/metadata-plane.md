# Phase 2 guarded lazy metadata plane

Date: 2026-08-24

Status: implemented production mechanism for lifecycle, chunk-record, dense-
descriptor, manifest, registry, and three-level run-record pages

## Boundary and invariant

This package connects the guarded geometry, metadata commit state machine, and
VM backend without putting state in payload. It provides:

- arithmetic chunk-to-lifecycle-record mapping;
- arithmetic target-page-to-commit-state/root mapping;
- a failure-atomic single-unit VM transaction;
- a two-level lazy commit hierarchy for lifecycle, chunk-record, and dense
  descriptor pages;
- a two-level lazy hierarchy and arithmetic resolver for owned-chunk manifests;
- a two-level lazy hierarchy and arithmetic resolver for owner-registry records;
- a three-level lazy hierarchy and arithmetic resolver for run-record pages.

No allocator metadata or allocator pointer resides in payload pages. Commit,
initialization, free-state, and rollback bookkeeping access metadata mappings
only. Normal malloc/free does not call this package: it is cold page-acquisition
work above the future owner-local arena.

## Geometry

The hierarchy has three guarded regions:

```text
commit root (eager, bounded)
  one 8-byte record per commit-state native page
    -> commit state (lazy)
       one 8-byte record per governed target native page
         -> lifecycle, chunk-record, or descriptor target page (lazy)
```

For a target address, checked arithmetic computes:

```c
target_unit = (target - target_base) / page_size;
state_index = plane_bias + target_unit;
state_record = state_base + state_index * 8;
state_page = align_down(state_record, page_size);
root_index = (state_page - state_base) / page_size;
root_record = root_base + root_index * 8;
target_page = align_down(target, page_size);
```

The lifecycle bias is zero. The chunk-record bias follows all lifecycle pages;
the descriptor bias follows all lifecycle and chunk-record pages; the manifest
bias follows all three; and the registry bias follows the manifest. Run-root
records follow the primary target records in the same state plane and govern
pages in a separate run commit-state region. Slab-root records follow them and
govern pages in the separate slab commit-state region used by local and remote
control shadows.
Bases, extents, multiply/add, and final record bounds are checked before any
integer-to-pointer conversion. There is no table, tree, hash, stored pointer,
or payload access.

At G16/4 KiB:

| Quantity | Count/size |
|---|---:|
| chunks / lifecycle records | 8,388,608 / 64 MiB |
| lifecycle target pages | 16,384 |
| chunk-record target pages | 262,144 / 1 GiB |
| descriptor target pages | 8,388,608 / 32 GiB |
| manifest target pages | 64 / 256 KiB |
| registry target pages | 64 / 256 KiB |
| primary target records | 8,667,264 / 66.1260 MiB |
| appended run-root records | 65,536 / 512 KiB |
| appended slab-root records | 262,144 / 2 MiB |
| page-rounded commit state | 70,276 KiB |
| commit-state pages | 17,569 |
| live root records | 17,569 / 140,552 bytes |
| page-rounded root | 140 KiB |
| run target pages | 33,554,432 |
| run commit-state records | 33,554,432 / 256 MiB |
| local + remote target pages | 134,217,728 |
| slab commit-state records | 134,217,728 / 1 GiB |

The 64-MiB lifecycle reservation is eight bytes per 2-MiB payload chunk, about
0.000381%. Commit state adds eight bytes per governed metadata page. Only the
140-KiB root is eagerly committed. At G1/64 KiB, lifecycle has four target pages
and the chunk plane has 128; state and root each round to one 64-KiB native
page. Native-page rounding, not a hidden 4-KiB assumption, controls all three
levels.

Dense eight-byte root/state records deliberately share cache lines because
commit is cold and happens at most once normally. One 4-KiB root-governed state
page contains 512 target or run-root records. A paused root owner can therefore
make that bounded group return `SKIPPED`, but cannot block unrelated state
pages.
Top-level selection must spread first-use attempts and try other groups. A
finer root or cache-line-spaced cold records remain policy/geometry alternatives
if stalled-first-touch or HITM evidence outweighs their resident cost.

## VM transaction

`nalloc_metadata_transaction_execute` owns one complete transition:

1. validate record, owner, backend, aligned range, and initializer;
2. try `UNCOMMITTED -> COMMITTING` once;
3. commit exactly one native page;
4. initialize the private page completely;
5. release-publish `COMMITTED`;
6. after initializer failure, publish `ROLLING_BACK`, decommit once, and
   restore `UNCOMMITTED`;
7. quarantine the unit after a failed/uncertain commit or rollback decommit.

Its outcomes are:

| Outcome | Meaning |
|---|---|
| `READY` | this caller published, or acquire-observed, complete metadata |
| `SKIPPED` | another transaction owns the unit; caller must not poll |
| `RETRYABLE` | initialization failed and rollback safely restored freshness |
| `QUARANTINED` | VM state or generation is uncertain; normal reuse forbidden |
| `INVALID` | precondition, corruption, or impossible internal transition |

The transaction performs at most one VM commit and, only after initialization
failure, one VM decommit. It contains no retry/wait loop, lock, allocator call,
or payload access. A failed commit is quarantined because the backend contract
does not promise failure atomicity. A successful whole-reservation release at
heap teardown is the final cleanup authority for quarantined units.

The initializer is mechanism injection, not policy. The plane supplies the
commit-state-page initializer, which atomically initializes every dense state
record. The caller supplies the lifecycle- or chunk-page initializer. This
keeps the transaction reusable for later guarded metadata categories.

## Two-level publication and memory order

`nalloc_metadata_page_ensure` first executes the root transaction for the
state page. It forms and dereferences the target state-record pointer only after
the root returns `READY`. The root's release publication and the observer's
acquire load make state-record initialization visible. It then executes the
target transaction.

Cold owner recovery uses the non-mutating companion
`nalloc_metadata_page_is_ready`. It performs the same checked mapping, reads
the always-accessible root first, and forms/dereferences the state record only
after observing root `COMMITTED`. It returns true only for target state
`COMMITTED`; it never commits, repairs, or touches the target page. This lets a
restored manifest reject forged or stale references before exact arena
validation dereferences guarded lifecycle, chunk, or descriptor metadata.

Commit claims use the state mechanism's acquire-release CAS. Publication and
rollback transitions use release CAS; `READY` observations use acquire loads.
No operation is sequentially consistent. A caller observing `COMMITTING` or
`ROLLING_BACK` returns immediately. A root-level skip prevents any access to
the still-inaccessible state page. A target-level skip touches only its
explicitly shared state record, never owner-local chunk state.

Metadata is not decommitted after publication in the initial policy. This
avoids a concurrent close protocol and keeps arithmetic routing stable. The
root remains accessible until geometry teardown; state and governed pages
remain independently guarded from payload.

The run hierarchy applies the same publication argument one level deeper. An
eager top record publishes a page of run-root records; the exact root record
publishes a run-state page; the exact state record publishes a run-record page.
The production resolver acquire-observes those three records in order and
short-circuits before every inaccessible child. See
[run-plane.md](run-plane.md).

## Verification

Focused GoogleTests cover:

- exact G16/4-KiB and G1/64-KiB sizes and first/last arithmetic mappings;
- canonical atomic-array initialization for root, state, and lifecycle pages;
- successful commit/initialize/publish and warm `READY`;
- immediate `SKIPPED` with no VM call when another owner holds a record;
- uncertain commit quarantine;
- initializer failure, successful rollback, and generation-safe retry;
- rollback-decommit failure quarantine;
- invalid work rejected before claim or VM access;
- state-page publication before target-record access;
- independent lifecycle/chunk targets sharing one initialized state page;
- first/last descriptor target mapping after stable lifecycle/chunk biases;
- descriptor state-page and target-page commit failure returning the logical
  reservation without descriptor publication;
- a stalled state-page owner while an unrelated caller returns and later
  retries;
- real platform bootstrap, state commit, lifecycle commit, and release.

Failure injection covers every fallible VM edge in this transaction. The
existing metadata-commit model tests cover stale stamps, generation exhaustion,
one-winner contention, recovery authorization, and release/acquire visibility.
The complete 172-test development, ASan+UBSan, and TSan suites pass.
Dependency-aware clang-tidy, clang-format, the dependency-free minimal build,
and MinGW Windows x64 cross-compilation also pass. Experiment-sanitizer results
at the original metadata-plane checkpoint remain historical rather than current
descriptor-publication evidence.

## Release benchmark and footprint

Seven-repetition optimized WSL2 AArch64 medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| lifecycle-record checked mapping | 2.67 ns | 2.55 ns |
| target-to-state/root checked mapping | 3.91 ns | 2.97 ns |
| cold synthetic commit transaction | 11.5 ns/item | 10.2 ns/item |
| transaction observes `READY` | 4.43 ns | 4.60 ns |
| transaction observes `SKIPPED` | 4.39 ns | 4.72 ns |
| warm two-level page ensure | 11.3 ns | 12.9 ns |

The synthetic cold result includes claim, two indirect mechanism calls, a
no-op VM backend call, no-op initializer, and publication; it excludes OS
latency and record reset. These are cold-mechanism baselines, not malloc/free
latency. The warm ensure deliberately measures checked mapping plus two acquire
observations; future arena policy should not call it on local allocation/free.

Production `.text` at the original lifecycle/chunk metadata-plane checkpoint:

| Object | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| metadata transaction | 544 bytes | 592 bytes |
| metadata plane | 324 bytes | 384 bytes |
| geometry bootstrap | 2,864 bytes | 2,973 bytes |
| complete core archive | 25,400 bytes | 27,656 bytes |

All public transaction/ensure paths are cold and out of line. AArch64 assembly
shows bounded branches/calls and no polling loop. Raw commands, repetitions,
environment, bootstrap update, and sizes are in
[`benchmark-results/2026-08-24-production-metadata-plane-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-metadata-plane-wsl2-aarch64.txt).
The later descriptor target-domain extension and current archive footprint are
recorded in [descriptor-publication.md](descriptor-publication.md).

## Next boundary

The top-level claim-group selector and exclusive owner-local page arena are
implemented in [page-arena.md](page-arena.md). Bounded descriptor publication
is implemented in [descriptor-publication.md](descriptor-publication.md).
Stable-domain registry recovery now uses the read-only commitment preflight and
is recorded in [owner-recovery.md](owner-recovery.md). Standalone run-head state
is implemented in [run-head.md](run-head.md); guarded run-shadow commitment and
its arithmetic resolver are implemented in [run-plane.md](run-plane.md).
Returned-run drain integration is implemented in
[returned-run.md](returned-run.md). Guarded manifest placement and production
recovery resolution are implemented in [manifest-plane.md](manifest-plane.md).
Guarded owner-registry placement and arithmetic token routing are implemented
in [registry-plane.md](registry-plane.md).
