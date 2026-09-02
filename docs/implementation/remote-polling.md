# Exact remote-return discovery for queued slabs

Date: 2026-08-30

Status: implemented and accepted for owner-side discovery. Abandoned-owner
reclamation remains the separate mechanism in
[abandoned-slab.md](abandoned-slab.md).

## Decision and ownership

Remote free remains the descriptor-routed single release RMW described in
[small-slab-remote.md](small-slab-remote.md). It writes only the selected
slab's isolated remote bitmap and never touches payload or owner-local state.
There is no owner notification word, shared queue, or second remote atomic.

The owner instead keeps every slab other than `slab[class]` in an exact
per-class circular `reuse_queue`. The queue has one 32-bit tail ID in
`nalloc_small_slabs`. The
same four bytes of existing external local-record padding have a state-dependent
owner-only meaning: a queued slab stores its encoded next ID, while
`slab[class]` stores `remote_poll_page`. `reuse_tail.next` is the first slab in
density order. A singleton points to itself; zero is an empty poll position
when the reuse queue is empty.

```text
slab[class]              allocation slab
reuse_tail[class]        final queued slab
slab[class].padding      remote_poll_page

reuse_tail.next -> first -> ... -> reuse_tail
```

The owner alone mutates the tail, links, local bitmap, and density-reorder bit.
A replacement or reuse selection queues the exhausted prior slab before
publishing `slab[class]`. Consequently a full slab is discoverable before any
remote return occurs; a later return only changes its authoritative remote
bitmap. This removes the timing-dependent full-to-partial insertion used by the
former chain.

`nalloc_small_slabs` remains 336 bytes, `nalloc_thread` remains 448 bytes, and the
allocator TLS wrapper remains 472 bytes. No descriptor, local-record, remote-line,
or payload byte was added.

## Prepare, consume, and transition

Ordinary allocation consumes `slab[class]` and its owner-local slot state
without reading queue state. Same-owner return to that slab changes only the
local bitmap. Same-owner return to a queued slab changes its local bitmap and
sets one owner-only class reorder bit. Remote return is unchanged.

Only exhaustion of `slab[class]` enters queue policy:

1. retry `slab[class]` and drain its exact remote bitmap;
2. select an already available dense or empty queue head;
3. inspect up to four exact queued slabs from the independent poll position;
   advance that position after every visit and stop after one complete
   queue cycle;
4. mark any local availability for later density ordering and, independently,
   acquire-drain any pending remote return in the same visit;
5. create a slab only if no reusable state was found.

Replacement enqueue, poll advance, and head removal are each O(1). Normal
refill supplies four times the generated slab-page count, so it inspects at
most four exact queued slabs. Four matches the preload workload's fixed maximum
of four in-flight producer/consumer lanes and remains replaceable policy. At
the eight-chunk hard-capacity boundary the caller supplies the 4,096-page arena
ceiling. Because every queued slab governs at least one page and queue
membership is exact, that bounded pass covers every queued slab without
scanning unused descriptors or slab interiors.

Discovery fairness is independent of density order. Every visit advances the
poll ID even when the slab already has local availability, so a sparse slab
cannot hide returned capacity behind it. A later density reorder rewrites reuse
links but preserves `remote_poll_page`; it therefore cannot restart a four-slab
window at the density head. Local availability and remote pending
are separate conditions: a slab which was already sparse and then receives a
remote return is drained in that same visit. New exhausted slabs append without
resetting the poll ID. The regression with five sparse slabs ahead of one
remotely returned full slab proves that repeated density reorder does not starve
the returned slab. For the four-lane 64-byte workload, deterministic testing
reaches a fixed five-slab ceiling rather than continuing to materialize
metadata pages.

## Density and reclamation

The queue includes full, dense, sparse, and empty slabs. Full nodes
sort after reusable nodes. Among reusable nodes, the existing policy keeps
dense slabs by increasing availability, then empty, then sparse by
increasing availability. Equal-occupancy nodes preserve their queue
order.

Local occupancy changes set the class reorder bit. Refill validates the entire
bounded circular topology before rewriting links, buckets nodes on a fixed
2,056-byte cold stack object, and republishes a closed ring. This remains an
O(number of queued slabs) cold policy operation with a production ceiling of
4,096 one-page slabs. It does not scan independently growing arena space to
reconstruct membership.

Empty retirement locates and unlinks an arbitrary node in the bounded queue.
If `slab[class]` is retired while the queue is nonempty, the first queued slab
is moved to `slab[class]` and receives the preserved `remote_poll_page` before
further allocation or retirement. External metadata continues to carry all
lifecycle information after logical payload release.

## Memory ordering

A remote writer performs one release OR. The owner snapshot may use relaxed
loads as hints: observing zero merely defers work while the slab stays in the
exact queue. A nonzero remote word is detached by acquire exchange. That
exchange synchronizes with the release OR; a return racing after it remains in
the remote word for the next poll visit. The owner alone merges detached bits
into the local bitmap, so no return is lost and no remote writer modifies the
owner's slab or reuse-queue line.

The preload lane's release-`EMPTY`/acquire-`EMPTY` handoff additionally proves
that all prior remote-return RMWs for that lane happen before its producer
reuses the lane. The allocator does not depend on that application-level edge
for correctness; it only makes the bounded-working-set regression
deterministic.

## Rejected cursor policy

The former mechanism scanned arena descriptors with one 12-bit cursor and
reset that cursor toward the previous `slab[class]`. A bounded retry experiment
kept the cursor on one full slab for three refills before advancing. Both
variants were rejected.

With several outstanding full slabs, creation added state at the same rate the
cursor could discover it. Resetting chased recent unavailable slabs; bounded
pinning could advance exactly when the oldest lane became ready. A repeated
four-lane model used 28 distinct slabs in 64 rounds, and optimized preload runs
continued to fault in `nalloc_small_slab_create` after warmup. Deeper warmup
only materialized more metadata and raised the pre-timed RSS.

The exact queue solves the information problem at the owner transition where
membership is already known. It does not add shared publication work to remote
free and deletes descriptor scanning, cursor packing, retry state, and
immutable-interior polling from this policy.

The rejected-policy evidence is retained in
[`2026-08-30-small-remote-investigation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-remote-investigation-wsl2-aarch64.txt)
and
[`2026-08-30-small-remote-cursor-fix-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-remote-cursor-fix-wsl2-aarch64.txt).

## Verification and cost

Focused tests cover empty/invalid budgets, singleton and multi-node polling,
direct slab drain, an older remote return behind newer full slabs, repeated
four-lane reuse, a sparse prefix longer than the polling window, poll-page
preservation during slab retirement, equal-density order, dense/empty/sparse
order, arbitrary retirement, corrupt links and premature cycles, randomized
live-set agreement, and the 4,096-node production ceiling. Existing concurrent bitmap, remote
fan-in, protected-payload, thread-close, and abandoned-owner tests cover the
shared return protocol and lifecycle edges.

`ReuseQueueFixture/remote_queue_poll` measures the normal four-slab polling
window for several queue lengths. `ReuseQueueFixture/reorder_and_consume`
measures the bounded density transition. The preload `remote-free` mode
supplies the end-to-end latency, page-fault, and RSS evidence.

On the pinned WSL2 AArch64 host, five interleaved optimized samples of two
million pairs in the 64-byte, batch-256, two-thread workload had medians of
13.794 ns/pair for nalloc, 83.752 ns for jemalloc, 191.849 ns for the system
allocator, and 216.220 ns for mimalloc; TCMalloc was not installed. Nalloc's
11.969--15.845-ns range exposes host variation, so the result is a
targeted regression gate rather than an allocator-wide ranking. Every nalloc
timed sample reported zero minor and major faults and flat timed RSS.
The exact commands, raw samples, environment, and footprint are in
[`2026-08-30-small-remote-poll-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-remote-poll-wsl2-aarch64.txt).

The final 419-test development suite passes. Focused ASan+UBSan and TSan suites
each pass 47/47, including sparse-prefix progress, poll-page preservation,
fan-in, protected payload, hard capacity, corruption, and the production
ceiling. Dependency-aware clang-tidy, clang-format, dependency-free GCC
Release, MinGW Windows x64, GCC/Clang Release, and `git diff --check` pass.
The exact commands and raw samples are recorded in the result file below.
Relative to base commit `f3b179d8`, the optimized GCC
Release DSO changes from 66,172 to 65,628 `.text` bytes (-544, -0.82%) and from
87,315 to 86,899 total section bytes (-416). The rejected two-16-bit-cursor
representation measured 69,628 `.text` bytes. There is no TLS, BSS,
mapped-metadata, or payload-metadata growth; the out-of-line poll is 604 bytes.
Repeated arena-membership validation is shared in one cold 88-byte helper,
while ordered reuse uses the topology established by queue
construction or reorder instead of rescanning arena membership.

## Next boundary

This reuse queue and `remote_poll_page` are owner-private and intentionally
discarded when a thread abandons
its domain. The stable manifest and bounded external scan remain the authority
for adoption, teardown, and abandoned-owner reclamation. NUMA placement and
retention policy remain independent of queue mechanics.
