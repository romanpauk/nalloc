# Phase 2 lock-free chunk lifecycle word

Date: 2026-08-24

Status: implemented production mechanism; guarded mapping, top-level selection,
owner-local page-arena integration, and the owner registry are complete

## Scope and representation

`nalloc_chunk_lifecycle_record` is a caller-owned C17 mechanism that connects
an already-cleared chunk-claim bit to publication of one exclusive owner. It is
one lock-free atomic 64-bit word in a separate dense shadow:

```text
[ 2: 0] state          3 bits
[31: 3] generation    29 bits
[63:32] owner token   32 bits
```

The concrete atomic type is opaque in C++. Records are eight-byte aligned and
arrayable without pointers. At the maximum G16 geometry, `2^23` chunks require
64 MiB of reserved lifecycle shadow, or eight bytes per 2-MiB payload chunk
(approximately 0.000381%). One 4-KiB lifecycle metadata page covers 512 chunks,
or 1 GiB of payload at 4-KiB native pages. Physical commitment remains lazy.

The lifecycle word is not embedded in the 128-byte owner-local page bitmap.
This preserves metadata-category separation and prevents rare lifecycle CAS or
inspection from invalidating the page arena's owner-written summary line. It
costs another sparse arithmetic shadow and a later guarded bootstrap mapping.

Eight adjacent lifecycle records share a cache line deliberately. This is cold,
explicitly shared chunk-acquisition state, not mutable local allocation state.
The benchmark below measures the resulting false-sharing ceiling. Top-level
selection must spread concurrent acquisitions across record lines; a
cache-line-spaced representation remains a policy/geometry alternative if
workload evidence shows lifecycle churn matters more than the eightfold
metadata-density difference.

## State machine and authority

The states are:

```text
UNINITIALIZED -> INITIALIZING -> OWNED -> RETIRING -> AVAILABLE
                         |                    |            |
                         +-> QUARANTINED <----+            +-> INITIALIZING

OWNED -> ABANDONED -> ADOPTING -> OWNED
                         |  |
                         |  +-> ABANDONED with a new generation
                         +----> QUARANTINED
```

Zero is the canonical `UNINITIALIZED` representation, but newly committed
storage is still established as a C atomic object through the initialization
API. A caller must clear the corresponding authoritative claim bit before
`begin_claimed`. That transition publishes its stable owner token and advances
the generation. It accepts only `UNINITIALIZED` or `AVAILABLE`.

An owner-generation stamp is the authority for every later transition. A stale
stamp cannot publish, retire, abandon, quarantine, or adopt the chunk. An
initialization rollback first release-publishes `AVAILABLE`; only then may its
transaction return the claim bit. Successful retirement similarly publishes
`AVAILABLE` only after descriptors, queues, and owner-local state are safe, and
then returns the claim bit with the claim group's release operation.

Abandonment is legal only after the caller is quiescent and has published the
stable registry entry and owned-chunk manifest. Adoption uses one acquire-release CAS from the exact
abandoned owner-generation stamp. Exactly one adopter wins; other callers
return immediately. Adoption rollback restores the old registry owner under
the new generation, so it cannot recreate the previous ABA identity. The
registry proof and final-return draining protocol remain a later package.

There is no normal transition out of `QUARANTINED`. An initializing, retiring,
or adopting transaction with uncertain cleanup may quarantine its exact stamp.
Heap teardown owns any recovery. This prevents capacity reuse from outrunning
metadata or VM cleanup.

## Progress and generation exhaustion

Every mutating operation performs at most one strong CAS. There are no retry
loops, locks, spinlocks, allocations, VM operations, payload accesses, or stored
pointers. A CAS failure returns `STATE_MISMATCH` when another canonical state is
present and `INVALID` for corrupt state. The mechanism is lock-free and bounded;
it is not a waiting protocol.

A thread paused in `INITIALIZING`, `RETIRING`, or `ADOPTING` can strand only
that chunk. Claim selection skips its cleared availability bit, and no thread
polls its lifecycle state. Recovery policy uses the published stable owner
token; a slow live owner is never stolen from. The test suite pauses one
initializer while another chunk completes claim and ownership publication.

Generation zero is reserved for `UNINITIALIZED`. The 29-bit generation advances
on every new claim lifetime and adoption attempt. It never wraps. A claim or
adoption at generation `2^29 - 1` atomically changes the record to
`QUARANTINED`, reports `GENERATION_EXHAUSTED`, and leaves output unchanged. The
caller must not return the corresponding claim bit.

## Memory order

- Claim-bit acquire precedes lifecycle initialization in the integrated path.
- `begin_claimed` uses acquire-release CAS, consuming the preceding returned
  lifetime and publishing the initializing owner.
- Initialization publication, rollback, retirement, abandonment, adoption
  completion/rollback, and quarantine use release CAS.
- `begin_adoption` uses acquire-release CAS so it consumes registry/queue writes
  preceding the old owner's release abandonment and publishes the adopter.
- Snapshots and canonical inspection use one acquire load.
- Returning the claim bit uses release `fetch_or` after lifecycle cleanup. A
  later successful claim-bit acquire therefore observes the retired record.

No operation uses sequential consistency. GCC and Clang AArch64 assembly emits
separate release-only and acquire-release outlined CAS helpers; the initial
generic implementation was rejected because it strengthened every transition
to acquire-release.

## Verification

Nine GoogleTests cover:

- exact eight-byte layout, alignment, runtime lock-free capability, and zero
  representation;
- initialize/publish/retire/rollback transitions and stale-stamp rejection;
- abandonment, adoption, adoption rollback, and nonreused generations;
- 50,000 operations against an independent state-transition model;
- eight simultaneous adopters with exactly one winner;
- a paused initializer while another claimed chunk reaches `OWNED`;
- claim and adoption generation exhaustion without wrap;
- exact-stamp quarantine from initializing, retiring, and adopting states;
- null, invalid, state-mismatch, output-stability, and corrupt-encoding cases.

The complete 120-test suite passes in development, ASan+UBSan, TSan, and the
experiment sanitizer build. Dependency-aware clang-tidy, clang-format, the
dependency-free minimal build, and MinGW Windows x64 cross-compilation pass.
The required 64-bit atomic is lock-free on the measured AArch64 host.

## Release benchmark and footprint

Seven-repetition optimized WSL2 AArch64 CPU medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| begin claim + abort, two CAS | 8.56 ns | 8.44 ns |
| full ownership lifetime, four CAS | 17.1 ns | 18.3 ns |
| begin adoption + restore, two CAS | 8.34 ns | 8.12 ns |
| acquire snapshot | 1.57 ns | 1.43 ns |
| adjacent records, 2 threads | 52.3 ns | 61.1 ns |
| adjacent records, 4 threads | 149 ns | 194 ns |
| adjacent records, 8 threads | 498 ns | 587 ns |
| cache-line-spaced records, 2 threads | 8.70 ns | 9.55 ns |
| cache-line-spaced records, 4 threads | 9.66 ns | 8.85 ns |
| cache-line-spaced records, 8 threads | 10.2 ns | 9.83 ns |

These are isolated lifecycle operations, not page refill or `malloc` latency.
The adjacent-record case intentionally makes independent records false-share;
the result is a ceiling and a top-level selection requirement, not a proposed
steady-state access pattern. Lifecycle records are never touched by local slab
allocation/free.

The production object contributes 1,480 bytes of `.text` with GCC and 1,920
bytes with Clang. The complete production archive is 22,190 and 23,989 bytes,
respectively. Public transitions and validation are cold/out of line.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-chunk-lifecycle-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-chunk-lifecycle-wsl2-aarch64.txt).

## Next boundary

The standalone state mechanism is recorded in
[metadata-commit.md](metadata-commit.md), and its guarded plane/VM integration
in [metadata-plane.md](metadata-plane.md). The bounded owner-local page arena
over exclusively `OWNED` chunks is recorded in
[page-arena.md](page-arena.md). The
[owned-chunk manifest](owned-chunk-manifest.md) now restores a quiesced arena
under the same stable domain token, so baseline thread-exit recovery need not
rewrite these per-chunk stamps. Complete registry/set/manifest orchestration
must still be added before production adoption is enabled by policy. The chunk-
level adoption states remain available for a future explicit cross-domain
transfer.
