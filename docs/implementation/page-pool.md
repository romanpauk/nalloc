# Phase 2 transactional page-pool shard

Date: 2026-08-24

Status: implemented reference mechanism; superseded as the production
synchronization design by lock-free chunk ownership

## Architectural disposition

This file records implemented behavior and measurements; it is not the target
production page-pool architecture. The TTAS shard lock can block all operations
selecting that shard if its owner is paused, and first-open currently holds the
lock across native VM calls. Sharding reduces the affected scope but does not
provide lock-free progress.

The replacement specified in
[the architecture](../architecture.md#101-ownership-hierarchy) claims whole
chunks through atomic available-chunk leaves and gives one page arena exclusive
mutation ownership of each claimed chunk. The existing page bitmap remains the
owner-local run mechanism. The exact directory and this wrapper remain useful
as an independent density model, failure-rollback oracle, and contention
baseline until replacement parity is established; they must not remain linked
into the final production allocator merely for compatibility.

The production progress claim excludes VM calls, which may block in the OS, but
no other allocator thread waits for the caller making such a call. Threads skip
initializing commit units and continue with other available chunks.

## Ownership and scope

The mechanism owns logical page-run allocation for at most 256 consecutive
geometry chunks. One isolated lock line serializes its directory, chunk bitmap,
and metadata-commit tracking. The caller owns shard selection, NUMA placement,
payload commitment, descriptor publication, retention, and reclamation policy.

This is allocator slow-path machinery. It is not used by the intended local
small-allocation bitmap path. The lock can cover a native VM call when a chunk
opens. Sharding keeps that rare wait local; the contention measurements below
make clear that many threads must not share one shard by default.

The lock uses a test-and-test-and-set 32-bit atomic. Acquisition is acquire and
release is a release store. Relaxed loads poll an already-owned lock. There is
no sequentially consistent operation. Initialization rejects a platform where
the word is not lock-free. This says only that the atomic instruction itself has
no hidden library lock; the TTAS algorithm is still lock-based.

## Fixed storage

`nalloc_page_pool_shard` is exactly 768 bytes and cache-line aligned:

| State | Bytes |
|---|---:|
| isolated lock line | 64 |
| pointer-free chunk directory | 640 |
| committed descriptor/chunk-record page tracking | 64 |

This is 3 bytes per addressable chunk. It stores no layout or backend pointer;
the future node pool will own those once and pass them to its shards. The final
tracking line reuses the hierarchical bitmap for up to 256 descriptor commit
units and an 8-bit mask for chunk-record commit units.

The 128-byte chunk records remain contiguous within each 256-chunk group. Each
group starts at a native-page boundary:

```text
group_stride = align_up(256 * 128, native_page_size)
record        = chunk_base
              + (chunk_id / 256) * group_stride
              + (chunk_id % 256) * 128
```

The stride is 32 KiB with 4-KiB and 16-KiB pages, and 64 KiB with 64-KiB
pages. The padding on 64-KiB systems prevents two independently locked shards
from governing records in one commit unit. It increases the G1/64-KiB sparse
chunk reservation from 4 MiB to 8 MiB without eager commitment or RSS.

The page-pool layer currently accepts native pages through 1 MiB. This bound
ensures that a dense descriptor commit unit never crosses a 256-chunk shard.
The architecture-supported 4/16/64-KiB profiles are within the bound.

## Allocation and failure transaction

Allocation under the shard lock first searches open partial chunks, then open
empty chunks. Only when neither can satisfy the run does it select the lowest
closed chunk. The final partial geometry chunk is checked before it is opened.
This preserves the density rule that existing chunks fill before new chunks
become active.

Opening a closed chunk is one publication transaction:

```text
commit containing chunk-record page if needed
commit containing dense-descriptor page if needed
initialize the external 128-byte record as empty
publish EMPTY in the directory
allocate the requested run
refresh the directory category and exact run tree
```

No payload page is committed, read, or written. Dense descriptors remain their
canonical zero/unused encoding. A later allocation-type transaction must commit
payload as required and publish the appropriate slab or page-run descriptors
before exposing an address to the user.

Every successful metadata commit is recorded before the next fallible step. If
the second commit fails, rollback decommits the first newly committed unit. A
successful rollback clears its bit. A failed rollback preserves the bit and
cleanup ownership, leaving no open chunk but allowing a later retry to reuse the
still-committed page. Outputs remain unchanged on failure.

Normal reuse makes no VM call. Metadata commitment grows monotonically in this
slice. Logical emptying does not decommit metadata; trimming remains a separate
policy operation.

## Inspection and invariants

The cold snapshot derives, rather than incrementally maintains:

- open chunks;
- allocated and available pages;
- committed descriptor and chunk-record pages;
- committed metadata bytes.

Canonical validation reads records only for published chunks. It verifies that
every open chunk has both required commit-unit bits, directory categories match
the external record, commit bits stay within the configured page-size bounds,
and allocated plus available pages reconcile. Closed/uncommitted records are
not accessed.

## Verification

Eight page-pool GoogleTests cover the 768-byte/cache-line layout, 4/64-KiB
record geometry, lazy opening, dense reuse, final partial chunks, exact
snapshots, invalid requests, both fallible commit points, rollback failure and
retry, 5,000 randomized operations against an independent density/run model,
eight-thread allocation with cross-thread release, and a real platform
commit/read/release smoke test. A directory test independently covers closed-bit
selection without reading closed records. The complete development suite now
contains 104 tests.

ASan+UBSan, TSan, the experiment sanitizer suite, dependency-aware clang-tidy,
clang-format, the dependency-free minimal build, and MinGW Windows x64
cross-compilation pass.

## Release benchmark and footprint

WSL2 AArch64 optimized, unsanitized CPU medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| warm one-page allocate + release | 224 ns | 197 ns |
| warm 32-page allocate + release | 224 ns | 197 ns |
| first open, synthetic zero-cost VM | 511 ns | 475 ns |
| first open, real platform VM | 2.70 us | 2.65 us |

The real first-open case includes two native metadata commits and the first
chunk-record write fault. The synthetic case isolates dispatch, initialization,
publication, and allocation without claiming an OS cost.

Independent-shard per-operation medians stay near the one-thread result:

| Threads | GCC | Clang |
|---:|---:|---:|
| 1 | 225 ns | 198 ns |
| 2 | 226 ns | 199 ns |
| 4 | 236 ns | 209 ns |
| 8 | 277 ns | 248 ns |

A deliberately shared shard costs 225/197 ns at one thread, 568/746 ns at two,
1.06/1.39 us at four, and 2.66/2.66 us at eight. Contended repetitions are more
variable than the independent runs. This is evidence for policy to spread
threads across shards, not a proposed common topology.

The page-pool object is 3,820 bytes with GCC and 4,740 bytes with Clang. The
record-geometry and closed-selection changes bring the complete production core
to 18,678 and 19,825 bytes respectively, increases of 4,388 and 5,232 bytes from
the directory checkpoint. `objdump` places allocation/release in cold text;
generic AArch64 emits an acquire CAS helper and a `stlr` release.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-page-pool-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-page-pool-wsl2-aarch64.txt).

## Next boundary

Do not add descriptor publication or allocator policy on top of this locked
wrapper. The production replacement is the atomic available-chunk claim plane
and owner-local page arena described in the architecture and roadmap. Its
256-chunk leaf group is implemented in [chunk-claim.md](chunk-claim.md), and its
per-chunk lifecycle/owner word is implemented in
[chunk-lifecycle.md](chunk-lifecycle.md), and guarded metadata commitment is
implemented in [metadata-plane.md](metadata-plane.md). The production
owner-local replacement is recorded in [page-arena.md](page-arena.md). It
reproduces exclusive page-run mutation and reverse-order rollback; density
selection remains replaceable policy above its caller-selected starting entry.
Descriptor publication follows only after the replacement passes its progress,
contention, footprint, and failure gates.
