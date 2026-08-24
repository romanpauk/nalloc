# Phase 2 lock-free metadata commit unit

Date: 2026-08-24

Status: implemented production state mechanism; guarded two-level mapping, VM
transaction, and owner-local page-arena integration are complete

## Scope and representation

`nalloc_metadata_commit_record` is an allocation-free C17 mechanism for one
policy-selected metadata commit unit. It does not choose unit size, call the VM
backend, or initialize the governed metadata. One successful caller owns that
transaction; every contender returns immediately. The record is one lock-free
atomic 64-bit word in an independently accessible metadata plane:

```text
63                       32 31                         3 2       0
+--------------------------+-----------------------------+---------+
| stable owner token (32)  | nonwrapping generation (29)| state(3)|
+--------------------------+-----------------------------+---------+
```

There are no pointers. The concrete atomic type is opaque in C++. Records are
eight-byte aligned and densely arrayable. Eight records intentionally share a
cache line because metadata commitment is cold page-acquisition work, never
local allocation/free state. Top-level selection must spread simultaneous
commit attempts across record lines; universal 64-byte padding would multiply
this cold metadata by eight.

The state plane must be accessible before any governed metadata page. The
implemented root/state hierarchy enforces that order; see
[metadata-plane.md](metadata-plane.md). With one record per 4-KiB native page,
the maximum G16 lifecycle plane needs
16,384 records (128 KiB) and the 1-GiB chunk-record plane needs 262,144 records
(2 MiB). Thus this conservative page-granular baseline is 2.125 MiB of commit
state for those two planes at the largest geometry. Larger commit units may
reduce the cost, but must not couple unrelated hot ownership or enlarge the
capacity stranded by one stalled initializer without measurement.

Descriptor publication appends 8,388,608 native descriptor pages to the same
arithmetic hierarchy at G16/4 KiB. Their additional 64 MiB of lazy state and
128 KiB of page-rounded eager root growth are recorded in
[metadata-plane.md](metadata-plane.md); the standalone record mechanism and its
eight-byte cost do not change.

## State and transaction contract

```text
UNCOMMITTED --try_begin/acq_rel--> COMMITTING
     ^                                  |
     | abort before any VM mutation     | VM commit + initialization succeed
     |                                  v
     +----------------------------- COMMITTED
     |
     | successful decommit
     |
ROLLING_BACK <--- initialization failure --- COMMITTING
     |                                            |
     +------------- uncertain failure -----------+
                           |
                           v
                      QUARANTINED
```

`try_begin` performs one acquire load and at most one acquire-release CAS. One
caller receives `ACQUIRED`; a caller observing `COMMITTED` receives `READY`;
callers observing `COMMITTING` or `ROLLING_BACK` receive `SKIP`. CAS losers also
return without retrying, even if the winner completed or rolled back before the
loser classified the result. Selection policy tries another unit rather than
polling this one.

The implemented VM transaction follows these steps:

1. validate the range and initializer before claiming the record;
2. claim `UNCOMMITTED -> COMMITTING`;
3. call VM commit and initialize every record in the unit privately;
4. release-publish `COMMITTED` only after initialization is complete;
5. on initialization failure, publish `ROLLING_BACK`, decommit, and restore
   `UNCOMMITTED` only when decommit succeeds;
6. quarantine after a failed or otherwise uncertain commit or decommit.

The current VM interface deliberately does not promise that a failed range
operation leaves the complete range unchanged. Consequently a failed commit is
not retryable merely because it returned an error. `abort_unstarted` is legal
only before any possibly state-changing VM call. `finish_rollback` is legal
only after successful decommit established inaccessible memory with fresh
zeroes on recommit. The wrapper injects failure at every fallible VM step and
encodes this sequence rather than asking callers to improvise it.

Generations make stale transaction stamps fail instead of completing a newer
attempt. They never wrap: exhaustion atomically quarantines the unit. Normal
code has no transition out of `QUARANTINED`; heap teardown owns cleanup.

## Stalled-owner recovery

An observed `COMMITTING` record is not evidence that its owner is dead.
`try_recover` therefore has a strict external precondition: a stable registry
must prove the old owner abandoned the exact stamp, and the backend plus
initializer must prove same-range commit/reinitialization safe and idempotent.
Only one recovery CAS can replace the owner and increment the generation. Other
recoverers skip the new `COMMITTING` stamp.

No backend capability currently establishes that precondition. Production
integration must therefore skip a live/unknown initializer and quarantine a
registry-confirmed abandoned uncertain unit. Adding an idempotent-commit
capability requires platform and fake-backend evidence; the state mechanism is
ready for it but does not assume it.

## Memory order and progress

- `try_begin` and authorized recovery use acquire-release CAS. Acquire consumes
  a preceding successful rollback before reuse; release publishes the exact
  transaction owner.
- publish, abort, begin/finish rollback, and quarantine use release CAS.
- a `READY` result and snapshots use acquire loads, observing initialization
  preceding `COMMITTED`.
- failed acquisition/recovery CAS uses acquire because its returned actual
  value may be a winner's `COMMITTED` publication and authorize metadata
  access; stale transition CAS failure remains relaxed because it authorizes
  no access.

No operation uses sequential consistency. There is no lock, retry loop, OS
call, allocator call, payload access, or stored pointer. A paused transaction
can strand only its policy-bounded unit; unrelated units remain claimable. VM
calls may block their caller in the OS, but no allocator thread waits for that
caller.

## Verification

Eleven GoogleTests cover the exact layout and runtime lock-free gate; zero state;
publication and stale stamps; completed rollback before retry; 50,000
operations against an independent retry/recovery model; permanent quarantine;
sixteen-way one-winner contention; progress beside a stalled unit;
release/acquire visibility; eight-way one-winner recovery; corruption; and
generation exhaustion; and invalid argument/output stability. The complete
development suite contains 131 tests.

TSan is required for this shared mechanism. The complete 131-test development,
ASan+UBSan, TSan, and experiment-sanitizer suites pass. Dependency-aware
clang-tidy, clang-format, the dependency-free minimal build, and MinGW Windows
x64 cross-compilation also pass. The required 64-bit atomic is lock-free on the
measured AArch64 host.

## Release benchmark and footprint

Optimized WSL2 AArch64 medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| begin + abort, two CAS | 8.76 ns | 8.62 ns |
| begin + rollback + finish, three CAS | 12.7 ns | 12.7 ns |
| observe `COMMITTED`, acquire load | 2.23 ns | 2.27 ns |
| skip `COMMITTING`, acquire load | 2.25 ns | 2.48 ns |
| adjacent records, 2 threads | 54.9 ns | 53.4 ns |
| adjacent records, 4 threads | 184 ns | 162 ns |
| adjacent records, 8 threads | 460 ns | 497 ns |
| cache-line-spaced records, 2 threads | 8.54 ns | 8.52 ns |
| cache-line-spaced records, 4 threads | 8.96 ns | 8.80 ns |
| cache-line-spaced records, 8 threads | 10.0 ns | 10.0 ns |

These are isolated state costs, not VM commit, page-refill, or `malloc`
latency. Adjacent records deliberately false-share and establish a selection
policy requirement. Spaced records remain close to the single-thread result.

The production object contributes 1,384 bytes of `.text` with GCC and 1,724
bytes with Clang. The complete production archive is 23,574 and 25,713 bytes,
respectively. Optimized AArch64 assembly contains one acquire load plus at most
one outlined acquire-release CAS in `try_begin`; transition functions contain
one release CAS. All public functions are cold/out of line.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-metadata-commit-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-metadata-commit-wsl2-aarch64.txt).

## Next boundary

The guarded mappings and fake-backend-tested VM transaction are complete and
recorded in [metadata-plane.md](metadata-plane.md). Their top-level claim and
owner-local integration is recorded in [page-arena.md](page-arena.md).
Descriptor publication is implemented in
[descriptor-publication.md](descriptor-publication.md), and standalone run-head
state in [run-head.md](run-head.md). Guarded run-shadow commitment and its
arithmetic resolver are implemented in [run-plane.md](run-plane.md); owner
recovery is recorded in [owner-recovery.md](owner-recovery.md) and
[returned-run.md](returned-run.md). Guarded manifest placement and production
recovery resolution are implemented in [manifest-plane.md](manifest-plane.md).
