# Historical returned medium-run reconciliation

Status: historical exact-run checkpoint. Its source, registry queue, tests, and
benchmarks were removed on 2026-08-26. Current remote return uses the isolated
unit-slab bitmap described in [unit-slab.md](unit-slab.md).

This slice turns an acquire-detached owner-registry run chain into exact
descriptor retirement and owner-local page-bitmap returns. It uses only
external metadata. Payload addresses are calculated solely to validate the
recorded user offset/alignment; payload bytes are never read, written, or used
as links.

## Boundary and resolver

The reusable reclaimer accepts an owner-local page arena, geometry, the first
compact page ID, and an injected run-record resolver. The resolver has one
strict responsibility:

```text
page ID -> exact accessible external run-head record
```

This separates cleanup mechanics from guarded run-shadow commitment policy. The
production source now uses [run-plane.md](run-plane.md): checked arithmetic over
the reserved run region acquire-proves all three metadata levels committed
before returning a record. Isolated reclaimer tests retain a direct compact-ID
fixture so they can inject resolution failures. The indirect call is cold
medium-run cleanup, never local allocation/free or the one-atomic small remote-
free path.

The source is two transient machine words. Reconciliation uses one 32-byte
stack entry and returns a four-byte result. It adds no persistent production
metadata, pointer link, payload byte, VM reservation, commit-state record, or
eager resident page. Test-only run-record capacity increased to exercise the
production ceiling; it is not linked into `nalloc_core`.

## Validation and retirement

The chain is processed in two passes. The first pass performs no mutation and
requires every entry to satisfy all of these conditions:

- page ID is valid and inside the configured payload geometry;
- the resolver supplies its exact accessible external record;
- state is `RETURNED` under the arena's unchanged stable owner token;
- generation, immutable fields, reserved bits, and external next ID are
  canonical;
- page count remains within one chunk and is at least two;
- recorded user offset plus usable size fits the run;
- reconstructed user address satisfies the recorded power-of-two alignment;
- the owner's ordinary page bitmap still marks the complete run allocated;
- the external descriptor span is an exact page-run span, not a slab.

The second pass rereads the same immutable chain and, for each entry:

1. acquire-release claims `RETURNED -> RETIRING` with the exact stamp;
2. validates and clears the complete external descriptor span;
3. returns the logical pages to the owner-only ordinary bitmap;
4. release-publishes run-head `AVAILABLE`.

Descriptor retirement is failure-atomic with respect to bitmap return: if the
bitmap rejects the return, the descriptor span is restored. An unexpected
failure after preflight quarantines the exact run where possible and reports
how many preceding entries were reclaimed. The owner-recovery transaction then
terminally quarantines the domain, retaining all external state for diagnosis.

## Bound and progress

Every medium run spans at least two pages. One ownership domain contains at
most eight 512-page chunks, therefore a detached chain has this exact ceiling:

```text
8 * 512 / 2 = 2,048 run heads
```

Both passes stop at 2,048. A valid chain of exactly that length ending in the
invalid page-ID sentinel succeeds; a longer chain or cycle is corrupt. There
is no allocation, recursion, tree, hash, unbounded pointer chase, lock, VM
operation, or payload access. Work is linear in the number of detached runs,
with a fixed production maximum.

Registry head detachment retains its existing weak-CAS loop. Concurrent
publishers may cause retries, but each failed CAS means shared publication
progress; it is lock-free, not wait-free. New returns published after a
successful detach remain on the new registry head for the reactivated owner.

## Recovery failure boundary

Before detachment, manifest or arena validation failure can safely restore
registry `ABANDONED` and republish its advisory bit. After detachment, rollback
cannot generally reconstruct a malformed chain without risking lost cleanup
ownership. Recovery therefore uses a distinct terminal boundary:

```text
ADOPTING -> QUARANTINED
```

The transition preserves any publisher count. New leases reject the terminal
state, while a publisher that acquired its lease earlier may finish and release
it. Such a publisher may leave more external returned metadata attached to the
quarantined record; that state remains deliberately retained rather than
silently reused. No unrelated owner or node-global structure is blocked.

The Phase 5 medium runtime applies the equivalent boundary while the original
owner is still `ACTIVE`. It validates the arena before detaching. Once detached,
every non-successful reclaimer outcome terminally quarantines that exact active
domain; an invalid result is no longer allowed to escape as a recoverable
owner state. The active quarantine CAS preserves outstanding leases and retries
publisher-count interference without waiting for publishers to release.

## Verification and measured cost

Nine focused reclaimer tests cover a complete chain, empty no-resolution path,
a representative 32-page run, malformed tail, impossible payload shape,
bounded cycle rejection, second-pass failure, exact 2,048-run production
ceiling, and invalid/owner-mismatch handling. Two recovery integration tests
cover successful detach/
reclaim/reactivation and exact-domain quarantine with a pre-existing publisher
lease. The complete 229-test development, ASan+UBSan, and TSan suites pass,
along with dependency-aware clang-tidy, clang-format, the dependency-free
Release build, and MinGW Windows x64 cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Detached chain | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| one run | 334 ns | 327 ns |
| 64 runs | 4,471 ns | 4,335 ns |
| amortized, 64 runs | 69.9 ns/run | 67.7 ns/run |

Benchmark reset work is excluded with per-iteration pause/resume, whose fixed
timer overhead makes the one-run result a conservative framework ceiling. The
64-run result better represents the mechanism's amortized cost. It includes
both validation and retirement passes, descriptor clearing, two run-head CAS
operations per run, and owner-local bitmap return; it excludes registry detach,
VM, payload, and OS work.

The new reclaimer object has 756/796 bytes of executable sections and 908/988
bytes in the `size` text column with GCC/Clang. The complete core archive is
45,844/51,180 text bytes, a 1,464/1,844-byte increase over the owner-recovery
checkpoint including all integration changes and unwind accounting. Reusing
the existing snapshot/field/link readers instead of adding a specialized
combined reader saves 220/248 archive text bytes at a measured cost of about
4.3/2.9 ns per run in the 64-run GCC/Clang case. This cold-path code-size trade
is accepted.

Raw commands, variability, footprint, and assembly notes are in
[`benchmark-results/2026-08-24-returned-run-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-returned-run-wsl2-aarch64.txt).

## Production integration update

The selected three-level native-page geometry and production resolver are
recorded in [run-plane.md](run-plane.md). With production resolution, the
current 64-run medians are 85.0/86.5 ns per run for GCC/Clang. Guarded manifest
placement and stable-domain recovery are complete. The reclaimer is now
composed by [medium-runtime.md](medium-runtime.md); external payload commitment
state is the next medium VM-lifecycle boundary.
