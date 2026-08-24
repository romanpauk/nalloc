# Phase 2 chunk page bitmap

Date: 2026-08-24

Status: implemented production mechanism; no node pool or VM commitment

## Mechanism

Each geometry chunk has a fixed 128-byte page-allocation record. The first
cache line is eight 64-bit leaf words covering all 512 native payload pages. A
set bit means that page is logically available. The second cache line contains:

- an eight-bit nonempty-word summary;
- byte-sized free-prefix, free-suffix, and longest-free-run values per word;
- 16-bit chunk-wide prefix, suffix, and longest-run summaries;
- the valid page and leaf-word counts needed by the final partial chunk.

There is deliberately no mutable used/free counter. Cold availability queries
use `popcount` over the leaves. Invalid high bits in a partial final word are
always zero and canonical validation recomputes every summary independently.

The 128-byte stride is part of address geometry. A 64-byte record cannot hold
512 allocation bits plus even an eight-bit leaf summary. The selected two-line
layout preserves every payload page and avoids a pointer to secondary metadata:

```text
cache line 0: eight 64-bit free-page leaves
cache line 1: word summaries and chunk run summaries
```

Chunk mutation is page-arena slow-path work under exclusive ownership, so
touching both lines does not violate the local slab fast-path single-writer
budget. The summary line supports owner-local run selection without scanning
every leaf. The implemented exact hierarchical directory also consumes it as a
reference mechanism, but the production concurrent claim plane does not mutate
an exact shared run tree.

## Allocation and release

Single-page allocation uses the nonempty-word mask and then the selected leaf,
requiring two trailing-zero searches before clearing the bit. Run allocation is
first-fit within one chunk. It rejects immediately when the cached chunk
longest run is too short, then scans at most eight word summaries. Runs that
cross word boundaries combine the carried suffix with the next prefix; runs
within a leaf are found with word operations.

Allocation clears every affected range only after a run is found. Checked
release first validates the complete range and verifies that every returned bit
was allocated, then sets all bits. This prevents a partially applied release
when the request overlaps an already-free page. Only affected word summaries
are recomputed; one combined pass updates chunk prefix, suffix, and longest.

The mechanism supports one through 512 valid pages, including a partial final
geometry chunk. Larger medium allocations will use a later contiguous-chunk or
large-region mechanism rather than crossing this record implicitly.

## Geometry cost

Changing the chunk stride from 64 to 128 bytes grows the G16 chunk shadow from
512 MiB to 1 GiB of sparse virtual address space. The complete G16 metadata
reservation becomes about 673 GiB beside the payload window. G1 with 64-KiB
native pages reserves 4 MiB for chunk records. Only records for opened chunks
will be committed. The logical record cost remains 128 bytes per active
512-page chunk before higher-directory state; physical commitment is rounded to
native-page units.

This was the dense-record checkpoint. The later transactional reference pool
page-aligns each 256-record group, increasing the G1/64-KiB sparse reservation
to 8 MiB so independent ownership/commit groups do not share a commit unit. The
record itself remains 128 bytes; see [page-pool.md](page-pool.md).

## Verification

Seven GoogleTests cover the two-cache-line layout, full and partial chunks,
single-page exhaustion, split/coalesce and cross-word runs, transactional
invalid release, corrupt summaries, and 20,000 deterministic randomized
operations against an independent 512-element boolean first-fit model. The
model also recomputes exact availability and longest runs after every operation.

At this package checkpoint the complete development suite contained 88 tests.
ASan+UBSan, TSan, the
experiment sanitizer build, dependency-aware clang-tidy, clang-format, a
dependency-free minimal build, and MinGW Windows x64 cross-compilation pass.

## Release benchmark and footprint

Seven-repetition WSL2 AArch64 release CPU medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| single-page allocate + release | 36.3 ns | 37.3 ns |
| 1-page run allocate + release | 39.6 ns | 38.0 ns |
| 4-page run allocate + release | 40.2 ns | 38.2 ns |
| 16-page run allocate + release | 39.2 ns | 39.1 ns |
| 64-page run allocate + release | 36.5 ns | 38.6 ns |
| 65-page run allocate + release | 44.1 ns | 47.3 ns |
| 256-page run allocate + release | 59.9 ns | 58.1 ns |
| 512-page run allocate + release | 92.3 ns | 90.3 ns |
| initialize + allocate 512 singles | 7.68 us | 7.83 us |

The recycle cases include both summary updates: allocation followed by checked
release. The 512-single case is about 15 ns per page and does not include
release. These are isolated page-bitmap mechanism costs, not malloc fast-path
latencies. They apply equally when the record is mutated by a locked reference
pool or its intended owner-local page arena.

The first optimized GCC implementation occupied 5,268 bytes because three
fixed-bound aggregate loops were aggressively unrolled. Combining them into one
pass and marking this slow-path boundary cold/noinline reduced the production
object to 2,484 bytes with GCC and 2,448 bytes with Clang without a measured
steady-state regression. At this package checkpoint the complete production
core was 11,172 and 11,631 bytes respectively.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-page-bitmap-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-page-bitmap-wsl2-aarch64.txt).

## Next boundary

The pointer-free directory over `free_longest` is now recorded in
[chunk-directory.md](chunk-directory.md), its locked transactional reference is
recorded in [page-pool.md](page-pool.md), and the first production lock-free
claim leaf is recorded in [chunk-claim.md](chunk-claim.md). Its lifecycle/owner
word is recorded in [chunk-lifecycle.md](chunk-lifecycle.md), and commit-unit
mapping in [metadata-plane.md](metadata-plane.md). Its exclusive owner-local
integration is recorded in [page-arena.md](page-arena.md).
