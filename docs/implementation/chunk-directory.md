# Phase 2 hierarchical chunk directory

Date: 2026-08-24

Status: implemented reference mechanism; exact shared directory is not the
production lock-free chunk-selection design

## Shard layout

The directory is a caller-owned, allocation-free C17 mechanism for up to 256
consecutive compact chunk IDs. A shard is exactly 640 bytes, cache-line aligned,
and stores no pointer:

| State | Representation | Bytes |
|---|---|---:|
| full chunks | 256-bit leaf bitmap + word summary | 40 |
| partial chunks | 256-bit leaf bitmap + word summary | 40 |
| empty chunks | 256-bit leaf bitmap + word summary | 40 |
| exact partial-run hierarchy | 255 internal 16-bit maxima | 510 |
| base ID/count and alignment | compact fixed fields | 10 |

This is 2.5 directory bytes per addressable chunk. The implemented reference
page pool owns it under one shard lock; the directory itself deliberately has
no lock, allocator call, TLS, or global singleton. Its only stored address
identity is a 32-bit first chunk ID.

The reusable 40-byte hierarchical bitmap has four 64-bit leaves and an 8-bit
nonempty-word summary. Finding the first set bit at or after an index uses the
summary plus `ctz`, without a pointer list. It is also used independently of the
chunk directory.

## Categories and lifecycle

An addressable chunk is exactly one of:

```text
CLOSED   absent from every bitmap; its record need not be committed
FULL     open with no free page
PARTIAL  open with some, but not all, pages free
EMPTY    open with every valid page free
```

Publishing or refreshing an open chunk derives its category from the canonical
external page bitmap and moves one bit between the three category maps. Closing
is allowed only from `EMPTY`; it removes the bit before a later layer decommits
the record. Canonical validation checks category disjointness and open records,
but intentionally never reads a closed record.

Directory mutation requires exclusive ownership by its caller. No atomic is
paid inside the mechanism. The implemented page-pool wrapper provides that
ownership as one locked transaction, making this directory a useful exact
reference model but not the production concurrent selection mechanism.

The production design instead atomically claims a whole chunk and mutates its
page bitmap through one owner-local page arena. A per-node atomic claim plane
uses advisory summaries and never maintains this directory's exact partial-run
tree concurrently. Exact density selection remains local to chunks already
owned by a thread.

## Exact density-biased search

Page allocation first searches `PARTIAL`, then `EMPTY`. This enforces the
prospective density rule that already-open, partly occupied chunks fill before a
new empty chunk is consumed.

Partial search is exact for arbitrary requests from one through 512 pages. The
255-node array is the internal half of a complete binary max tree; leaves remain
the arithmetically adjacent external chunk records. Updating one chunk refreshes
one bottom pair and eight ancestors. Search follows the lowest child whose
maximum free run satisfies the request, returning the lowest qualifying partial
chunk in eight steps.

Empty selection uses the hierarchical category bitmap and verifies the record's
valid length. Normal chunks have 512 valid pages; only the final geometry chunk
may be short, so fallback normally examines one candidate. The generic shard
still handles multiple short records correctly with bounded bitmap iteration.

The directory does not choose a NUMA node, retention state, or shard. Those are
replaceable policies above this mechanism. It exposes deterministic first-fit
within the selected shard so policy can order shards without hidden behavior.

## Verification

Two GoogleTests cover the reusable bitmap across 1/63/64/65/255/256-bit
boundaries, set/clear transitions, start-index search, invalid bits, and summary
corruption. Five directory tests freeze the 640-byte layout, cover full/partial/
empty/closed transitions, exact partial preference, short empty chunks, tree
updates at both endpoint leaves, invalid geometry, overlapping categories, and
5,000 randomized updates/searches against an independent density-biased model.

The randomized model leaves closed records noncanonical, confirming that
validation and selection do not access uncommitted-category state. The complete
development suite contains 95 tests. ASan+UBSan, TSan, the experiment sanitizer
build, dependency-aware clang-tidy, clang-format, the dependency-free minimal
build, and MinGW Windows x64 cross-compilation pass.

## Release benchmark and footprint

WSL2 AArch64 release CPU medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| exact partial lookup | 11.3 ns | 9.37 ns |
| empty fallback lookup | 3.10 ns | 3.41 ns |
| partial category/tree refresh | 123 ns | 88.2 ns |
| reusable hierarchical bitmap lookup | 1.71 ns | 1.52 ns |

The refresh benchmark includes canonical external-record validation, category
movement, and the eight-ancestor max-tree update. Lookups run without a lock in
the isolated mechanism benchmark. The locked reference-pool contention result
is recorded separately; replacement benchmarks must measure atomic claim
contention and independent owner-local arenas.

The directory object is 2,402 bytes with GCC and 2,286 bytes with Clang. The
generic hierarchical bitmap object is 716 and 676 bytes respectively. The
complete production core is now 14,290 bytes with GCC and 14,593 bytes with
Clang. Cold/noinline directory boundaries keep this machinery out of small
allocation call sites.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-chunk-directory-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-chunk-directory-wsl2-aarch64.txt).

## Next boundary

The caller-selected locked transaction is recorded in
[page-pool.md](page-pool.md). Its next use is as an oracle for the owner-local
chunk arena and atomic claim-plane replacement. The claim-plane leaf mechanism
is recorded in [chunk-claim.md](chunk-claim.md), and lifecycle publication is
recorded in [chunk-lifecycle.md](chunk-lifecycle.md). Guarded lifecycle and
commit-unit mapping is recorded in [metadata-plane.md](metadata-plane.md); the
production owner-local replacement is recorded in
[page-arena.md](page-arena.md). External descriptor publication follows that
replacement. Payload commitment and physical retention remain separate
policy-visible steps.
