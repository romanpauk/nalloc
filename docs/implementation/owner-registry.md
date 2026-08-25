# Owner registry and returned-run queue

Status: implemented baseline, 2026-08-24

This slice gives each allocator ownership domain a stable compact identity and
a cache-line-isolated shared publication record. It completes metadata-only
remote return for medium page runs by connecting the external
[run-head record](run-head.md) to a versioned MPSC head. It does not allocate
the registry plane or mutate an owner-local page arena. Guarded run storage is
now supplied separately by [run-plane.md](run-plane.md). Abandoned-domain
publication is a separate level-triggered bitmap; see
[abandoned-set.md](abandoned-set.md). Stable-domain recovery consumes one
detached chain through [returned-run.md](returned-run.md).

## Representation and limits

One registry record is exactly one 64-byte cache line:

```text
bytes  0..7   atomic lifecycle/generation/publisher word
bytes  8..15  atomic versioned returned-run head
bytes 16..63  zero padding
```

No field is a pointer. The first word is:

```text
[ 2: 0] state
[22: 3] active publisher count
[42:23] nonwrapping owner generation
[54:43] registry slot
[63:55] zero
```

An owner token is `generation << 12 | slot`. Generation zero is invalid. The
baseline supports 4,095 slots numbered 0 through 4,094 and 1,048,575
generations per slot. Exhaustion quarantines rather than wrapping. A fully
materialized maximum registry is 262,080 bytes; allocation and guarded
placement of that plane remain a bootstrap boundary.

The returned head packs a 32-bit page ID in its low half and a nonwrapping
32-bit mutation version in its high half. The version prevents head ABA when a
drain detaches a whole stack while publishers race. The mutation that reaches
the final version can still be drained: no later publisher can change that
head, so the sole drainer may replace it with the invalid ID while preserving
the maximum version. Later publications fail and quarantine their exclusively
claimed run records. A new owner-token lifetime resets the queue only after the
close proof.

## Lifecycle and publication leases

```text
UNINITIALIZED -> INITIALIZING -> ACTIVE -> CLOSING -> AVAILABLE
                                   |
                                   v
                               ABANDONED -> ADOPTING -> ACTIVE
                                      \------<------/   |
                                                        v
                                                   QUARANTINED

generation exhaustion -> QUARANTINED
```

Abandonment and adoption preserve the publisher count. Remote publishers may
acquire a lease in `ACTIVE`, `ABANDONED`, or `ADOPTING`, so a thread-exit race
does not redirect a return or lose it between owners. The token remains stable
through adoption; live descriptors therefore need no rewrite. Each lifecycle
operation is one exact CAS and returns immediately on interference. Policy may
retry or select other work, but the mechanism never waits for a state owned by
another thread.

An adopter that cannot preserve ownership of an acquire-detached cleanup chain
terminally transitions the exact domain from `ADOPTING` to `QUARANTINED`.
New publication leases reject that state. A lease acquired before quarantine
may still publish external cleanup state and release its count, so quarantined
records deliberately retain both their returned head and any nonzero in-flight
publisher count.

An active owner drain has the same post-detachment obligation. Its
`ACTIVE -> QUARANTINED` transition retries a CAS only when the shared publisher
count changes. It does not wait for that count to become zero: the successful
word preserves every outstanding lease, rejects new leases, and lets existing
publishers release from the terminal state. Continuous interference can starve
one caller but is system progress, so the operation is lock-free rather than
wait-free. This specialized retry is necessary because returning from a
one-shot failed CAS after detaching a malformed chain would lose terminal
cleanup ownership.

Final token reuse has a stronger precondition. The caller must independently
prove that no live descriptor can begin a new publication, then transition
`ACTIVE` or `ABANDONED` to `CLOSING`. Closing rejects new leases. Existing
publishers release their leases after publishing or quarantining their run.
`finish_close` succeeds only when the publisher count is zero and the returned
head is empty; otherwise it fails immediately. A stopped leased publisher can
strand reclamation and reuse of this one already-closing domain, but it cannot
block adoption, publication to other domains, or system-wide allocation. No
thread polls it and no lock is held.

This lease is deliberately absent from the small-object remote-free path.
Small frees retain the one-`fetch_or` bitmap design. A medium remote run return
is cold path work and performs two lifecycle RMWs around the returned-head CAS.

## Returned-run transaction

A legitimate remote return performs only external metadata operations:

1. Acquire a publication lease for the immutable owner token.
2. Win the exact run lifetime with `LIVE -> RETURNING`.
3. Write the current compact head ID into the run record and release-publish
   `RETURNED`.
4. Release-CAS `(version + 1, run_page_id)` into the registry head. A failed
   CAS rewrites the still-private external link and retries publication.
5. Release the publication lease.

The owner or sole adopter acquire-detaches the current head and follows
external page IDs. It reads each run's `RETURNED` state before its ordinary
next ID, retires descriptors and owner-local page bits, then completes the run
record lifetime. A pre-drain publication is in the detached list; a later one
remains at the registry head for the next drain. No run can appear twice
because only one free wins `LIVE -> RETURNING`.

The registry CAS loop is lock-free, not wait-free: contention can retry one
publisher, but a stopped publisher does not own the head CAS and cannot prevent
others from completing. All APIs are allocation-free and use no mutex,
spinlock, sequentially consistent operation, VM call, tree, hash, stored
address, or payload access.

## Memory order and cache ownership

- Activation claims with acquire-release, initializes the private record, and
  release-publishes `ACTIVE`.
- Lease acquisition uses acquire CAS. Lease release uses release CAS, allowing
  close to observe completion through an acquire control load.
- Abandon/adopt publication uses release or acquire-release CAS while retaining
  the exact token and publisher count.
- A run record release-publishes `RETURNED` before the registry's release head
  CAS. Drain acquire-CASes the head before following the external chain.
- Closing uses acquire-release; final availability uses release only after an
  acquire publisher/queue check.

The complete registry is explicitly shared cold state and occupies its own
cache line. It contains no owner-local active-slab/page-bitmap state. Medium
remote writers therefore invalidate only the domain's deliberately shared
line; same-thread small allocation and free do not access it.

## Verification and measured cost

Ten focused GoogleTests cover compact tokens, exact layout and lock-free
atomics; abandon/adopt/close/reuse; a paused publisher; integrated return and
drain; eight-producer concurrent publication racing one drainer over 256 runs;
return during abandonment/adoption; generation and queue-version exhaustion;
and corruption/output stability. The existing run-head tests also cover
still-private link rewrite and quarantine from `RETURNED`. The complete 193-test development,
ASan+UBSan, and TSan suites pass, along with dependency-aware clang-tidy,
clang-format, the dependency-free build, and MinGW Windows x64
cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| abandon + begin adoption + publish active | 14.5 ns | 14.2 ns |
| publisher lease, 1 thread | 8.91 ns | 13.7 ns |
| publisher lease, 2 threads | 53.8 ns | 72.4 ns |
| publisher lease, 4 threads | 377 ns | 371 ns |
| publisher lease, 8 threads | 1,030 ns | 1,218 ns |
| acquire empty drain | 2.37 ns | 2.14 ns |
| run activate + publish + drain + retire | 35.8 ns | 40.3 ns |

The adversarial lease benchmark makes every worker modify one domain's one
cache line continuously. Its scaling is intentionally recorded as a ceiling,
not presented as allocator throughput. It reinforces two boundaries: small
remote frees must remain a single isolated bitmap RMW, and realistic medium
cross-thread fan-in must be measured before considering this compact queue
final. Sharded returned heads are a replaceable later option if real workloads
justify their extra record footprint and drain work.

The production object has 2,812/3,488 bytes of executable sections with
GCC/Clang. The complete archive is 40,516/44,744 text bytes, a 3,700/4,564-byte
increase over the run-head checkpoint including archive unwind-table
accounting. AArch64 inspection shows the return transaction calls shared cold
run-head and lease helpers, then uses one release CAS retry loop on the compact
head. It contains no payload dereference or stronger-than-required ordering.

Raw commands, coefficients of variation, sizes, and assembly notes are in
[`benchmark-results/2026-08-24-owner-registry-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-owner-registry-wsl2-aarch64.txt).

## Next boundary

The global [abandoned-domain set](abandoned-set.md) begins one registry adoption
without an intrusive token link, and the
[owned-chunk manifest](owned-chunk-manifest.md) preserves its private arena.
[Stable-domain owner recovery](owner-recovery.md) now connects those pieces to
committed-metadata preflight, exact validation, rejection rollback, and
reactivation. [Returned-run reconciliation](returned-run.md) now consumes one
detached chain and adds terminal exact-domain quarantine when cleanup ownership
cannot be preserved. Guarded run-head commitment is implemented in
[run-plane.md](run-plane.md); guarded manifest and registry placement are
complete in [manifest-plane.md](manifest-plane.md) and
[registry-plane.md](registry-plane.md). Lock-free slot-range allocation and
nonzero-range discovery are complete in
[registry-slot-pool.md](registry-slot-pool.md). The production
[node pool](node-pool.md) now prepares those registry pages before publishing
direct scans. [Production owner-domain registration](owner-domain.md) now
activates and finally closes these records without fixture storage. The
registry is now also composed by the Phase 5
[explicit-context medium runtime](medium-runtime.md). Its active-owner drain
uses terminal quarantine for every post-detachment reconciliation failure.
