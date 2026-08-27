# Phase 2 lock-free chunk claim group

Date: 2026-08-24

Status: implemented production leaf mechanism, now backed by the reusable
atomic-slot claim core shared with large zones; top-level advisory selection and
the owner-local page arena are implemented separately; no NUMA placement policy

## Scope and ownership

`nalloc_chunk_claim_group` is a caller-owned C17 mechanism governing one through
256 consecutive chunk IDs on a 256-chunk boundary. It records only whether a
chunk may be claimed. A successful claim gives its caller the exclusive right
to begin the later chunk lifecycle; lifecycle publication and page-bitmap
mutation are not part of this primitive.

The group is exactly one 64-byte cache line:

| State | Bytes |
|---|---:|
| four authoritative `_Atomic uint64_t` availability leaves | 32 |
| advisory `_Atomic uint32_t` nonempty-word mask | 4 |
| first chunk ID, count, word count, reserved byte | 8 |
| explicit padding | 20 |

This is 0.25 bytes per governed chunk. A full G16 claim plane has 32,768 groups
and occupies 2 MiB if every group is materialized; exactly 1 MiB is authoritative
availability bits. Each 64-byte group governs 512 MiB of payload with 4-KiB
native pages. Adjacent groups cannot false-share their mutable state.

The cache line is deliberately shared by threads claiming from the same group.
It is cold page-acquisition state, never owner-local slab state. Top-level policy
must distribute threads across groups; the contention measurements below make
that requirement observable. The concrete C11 atomic type remains opaque in
C++, avoiding an assumption that C and C++ atomic representations are ABI
equivalent.

## Claim and release

One means available. The chunk wrapper validates chunk-domain geometry and
tail-calls the shared mapped atomic-slot mechanism with base `first_chunk` and
stride one. Claim starts at a caller-selected local hint, searches to
the end, wraps once, and uses `ctz` plus weak CAS to clear one authoritative
leaf bit. The CAS is acquire on success and relaxed on failure. A failure means
that another successful claimant changed the observed word, so retry preserves
system-wide progress. Output remains unchanged when no claim succeeds.

Release validates the compact chunk ID and performs a release `fetch_or` on its
authoritative leaf. The release publishes prior descriptor/lifecycle retirement
to a later successful acquire claim. If the leaf was previously zero, release
also sets its advisory summary bit with a relaxed RMW. While a leaf remains
nonempty, ordinary claim plus release therefore requires two atomic RMWs total:
one CAS and one `fetch_or`. Duplicate release is reported from the old leaf
value.

No operation contains a mutex, spinlock, allocation, VM call, stored pointer,
payload access, or sequentially consistent atomic.

## Advisory-summary protocol

The summary accelerates word selection but never owns availability. Claim first
uses the relaxed summary, then performs a complete circular scan of the four
authoritative leaves if the hinted search fails. A releaser paused after its
leaf OR but before its summary OR therefore cannot hide a chunk or block another
thread.

After making a leaf empty, a claimant clears the summary bit and acquire-loads
the leaf again. If a release raced with the clear, the claimant restores the
summary. A late summary publication may leave a harmless stale positive; the
next search observes an empty authoritative leaf and repairs it. A fallback
claim repairs a missing summary when the leaf remains nonempty.

The primitive is lock-free, not wait-free. CAS retries may starve one caller,
but each failed CAS implies another claim completed. A no-result return can be
transient under concurrent mutation; higher policy tries another group or
retries after observed progress. Snapshot and canonical-validation APIs require
external quiescence.

## Verification

Seven GoogleTests cover:

- the one-line layout, alignment, and runtime lock-free atomic gate;
- 1/63/64/65/255/256 chunk boundaries and circular search order;
- 50,000 deterministic randomized operations against an independent model;
- a releaser stalled between leaf and summary publication, plus late-summary
  repair;
- eight-thread unique exhaustion and cross-thread return;
- 160,000 concurrent claim/release operations with external duplicate tracking;
- invalid alignment, final-ID overflow, requests, IDs, duplicates, and outputs.

The complete 111-test suite passes in development, ASan+UBSan, TSan, and the
experiment sanitizer build. Dependency-aware clang-tidy, clang-format, the
dependency-free minimal build, and MinGW Windows x64 cross-compilation pass.
The required 32- and 64-bit atomics are lock-free on the measured AArch64 host.

## Release benchmark and footprint

The original standalone Phase 2 seven-repetition optimized WSL2 AArch64 CPU
medians were:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| claim + release, nonempty leaf | 8.17 ns | 8.81 ns |
| exhausted-group search | 18.4 ns | 17.8 ns |
| leaf-only return + stale-summary fallback claim | 19.7 ns | 17.9 ns |
| independent groups, 1 thread | 8.31 ns | 8.84 ns |
| independent groups, 2 threads | 8.44 ns | 9.05 ns |
| independent groups, 4 threads | 8.85 ns | 9.46 ns |
| independent groups, 8 threads | 10.3 ns | 10.7 ns |
| shared group, 1 thread | 8.32 ns | 8.98 ns |
| shared group, 2 threads | 53.2 ns | 64.0 ns |
| shared group, 4 threads | 264 ns | 284 ns |
| shared group, 8 threads | 885 ns | 865 ns |

These are isolated claim-plane operations, not page refill or `malloc`
latencies. The deliberately shared case repeatedly claims and returns chunks on
one cache line and is an adversarial policy baseline. Independent groups stay
near single-thread cost; production group selection must preserve that spatial
distribution. The stale-summary measurement includes its leaf-only release
preparation inside timing.

At that checkpoint the production object contributed 2,032 bytes of `.text`
with GCC and 2,244 bytes with Clang. The Phase 5 large-zone checkpoint factors
the protocol into a shared core and retains a tail branch from the chunk
wrapper. Its current 9.25/10.2-ns GCC/Clang claim+release regression check and
combined footprint are recorded in
[large-zone.md](large-zone.md). Claim/release and validation remain cold. Generic
AArch64 uses its standard outlined acquire-CAS and release-OR helpers; no
sequentially consistent instruction is emitted.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-chunk-claim-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-chunk-claim-wsl2-aarch64.txt).

## Next boundary

The external per-chunk lifecycle/owner-generation word and claimed-to-owned
transition are recorded in [chunk-lifecycle.md](chunk-lifecycle.md). The
guarded lifecycle/commit-state transaction is recorded in
[metadata-plane.md](metadata-plane.md). The bounded top-level selector and arena
transaction are recorded in [page-arena.md](page-arena.md). Claim bits return
only after lifecycle rollback or retirement is safe. Node placement,
claim-plane VM commitment remains above these mechanisms. Registry recovery is
recorded in [owner-recovery.md](owner-recovery.md); allocation-unit return
reconciliation is recorded in [unit-slab.md](unit-slab.md).
