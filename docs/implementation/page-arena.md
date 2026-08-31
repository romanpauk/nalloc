# Phase 2 claim directory and owner-local page arena

Date: 2026-08-24

Status: implemented through chunk ownership, local page ranges, slab descriptor
publication, isolated slab ranges, retained free-chunk backing, and dense-chunk
huge-page preference; NUMA placement and broader reclamation policy remain

## Boundary and ownership

This package replaces the locked reference page-pool synchronization path. It
contains two mechanisms:

- a shared advisory directory selecting among contiguous 256-chunk atomic claim
  groups;
- an exclusively owned arena holding a bounded set of `OWNED` chunks and
  mutating their external page bitmaps.

The directory and claim groups are cold explicitly shared state. Lifecycle and
metadata-commit words are cold shared publication state. The arena and each
owned 128-byte page bitmap have exactly one writer. No state or pointer is
stored in payload pages, and none of these operations reads or writes payload.

Raw page-run allocation still returns only an owner-local logical reservation.
The integrated cold publication call can now make that reservation
arithmetically routable through external descriptors. Payload commitment
remains a later policy boundary.

## Top-level advisory directory

`nalloc_chunk_claim_directory` represents at most 32,768 contiguous claim
groups, the exact G16 ceiling:

| State | Bytes |
|---|---:|
| 512 atomic group-hint words | 4,096 |
| 8 atomic nonempty-word hint words | 64 |
| first group, counts, explicit padding | 64 |
| total | 4,224 |

This is 0.0005035 bytes per governed chunk at the ceiling. The structure stores
no pointers; callers supply the claim-group plane. A starting group is policy
input, so future thread hashing, round robin, and NUMA-node placement do not
change the mechanism. `attempt_budget` is capped at eight authoritative group
attempts per call; higher policy retries after progress or tries another node.

The two summary levels are advisory. Selection first follows the upper hints,
then scans at most 512 group-hint words directly if an upper hint is stale
negative. After an authoritative group miss it clears that group's hint,
acquire-rechecks the group's leaves, and restores a racing return. An empty
group-hint word is cleared from its parent and acquire-rechecked the same way.
A return release-publishes the authoritative group bit before relaxed hint
publication. Therefore a thread paused between those operations may cause a
transient `UNAVAILABLE`, but cannot leave persistent hidden capacity. Callers
retry after observed progress or try another node; no allocator thread polls
the paused releaser.

At the G16 ceiling one selection attempt scans at most the 512 group-hint words
through each of the summary and direct-fallback passes. With the eight-attempt
cap, even adversarial stale positives/negatives cannot turn one API call into an
unbounded or quadratic search. The exhausted-path scan cost remains an explicit
benchmark target for later hierarchy tuning.

The directory's hint loads/RMWs are relaxed because they never authorize
ownership. The authoritative group CAS is acquire; group return is release. A
repair acquire-load exists only to close the clear-versus-return race. No
operation is sequentially consistent.

## Owner-local arena

`nalloc_page_arena` is 80 bytes:

| State | Bytes |
|---|---:|
| owner token, count, cursor, descriptor mask, reserved | 8 |
| eight `(chunk_id, generation)` entries | 64 |
| padding | 8 |

Eight chunks govern at most 4 GiB of payload at 4-KiB pages. This is an initial
bounded policy ceiling, not a frozen optimum. Compact IDs reconstruct the
external bitmap address arithmetically; the arena stores no metadata pointer.

Local run allocation starts at a caller-selected entry and wraps once through
at most eight owned chunks. This leaves density policy replaceable: policy can
choose or reorder the start without rewriting page mechanics. Same-owner return
derives the chunk and local page IDs, scans at most eight entries, and updates
the selected ordinary bitmap. Both paths use zero atomics, zero locks, zero OS
calls, zero global writes, and zero payload accesses. Runs never cross a chunk.

The 128-byte per-chunk bitmap reuses one padding byte for an owner-written
huge-page-advice success bit, with no layout growth. This is cold policy state
and is not read by ordinary run allocation or return.

## Acquisition, rollback, and retirement

One cold acquisition transaction owns this order:

1. validate arena capacity and claim-directory inputs;
2. clear one authoritative chunk-claim bit;
3. ensure the dense lifecycle metadata page;
4. transition the exact lifecycle record to `INITIALIZING` with a new
   owner-generation stamp;
5. ensure the chunk-record metadata page;
6. initialize only this chunk's 128-byte page bitmap;
7. release-publish lifecycle `OWNED`;
8. append the compact entry to the owner-local arena.

A native chunk-record metadata page contains multiple independent bitmap
records. Its commit initializer establishes accessible fresh storage, but does
not rewrite every record: each record remains logically inaccessible until its
own claim/lifecycle transaction initializes it. This prevents concurrent
acquirers sharing the native page from modifying each other's owner-local
records.

`SKIPPED` or safely retryable metadata work reverses lifecycle state before
release-returning the claim. An uncertain/corrupt metadata or publication edge
leaves the authoritative claim cleared and quarantines the exact lifecycle
transition when that record is accessible. Heap teardown retains final cleanup
authority. There is no wait, lock, helping loop, or repeated uncertain VM call.

Descriptor publication and retirement are recorded in
[descriptor-publication.md](descriptor-publication.md). One arena header byte
tracks which of the eight entries has observed an accessible descriptor page;
the bit follows entry compaction. An empty chunk retires in the opposite
publication order: verify every valid page free, verify every descriptor
`UNUSED` for a tracked entry, transition `OWNED -> RETIRING`, remove the local
arena entry, release-publish `AVAILABLE`, then release-return the authoritative
claim bit. Nonempty or still-described chunks are not retired. Metadata remains
committed under the initial policy.

## Dense-chunk huge-page hook

After a slab or medium run is committed and its descriptors are published, a
cold policy hook checks whether the owner-local page bitmap is full. Only then
does it scan the fixed 512 external descriptors and require every page to be a
canonical committed slab or page run. It advises the complete huge-aligned
payload interior at most once per successful ownership lifecycle.

The matching free-chunk transaction is owner-exclusive. It accepts only a
canonical ordinary bitmap with every valid page available, claims the complete
chunk, makes its external descriptor page accessible, and captures the free
descriptor state. If any page is fresh, one idempotent whole-range commit makes
the complete payload chunk accessible and the transaction publishes every
descriptor as `RETAINED` before returning the bitmap bits. The returned first
page is the geometry result already established by the transaction. A caller
may then apply huge-page preference while the range is complete and accessible
but still has no user allocation; partial free chunks are ineligible.

Skipped or retryable metadata work returns the complete logical claim. An
uncertain metadata edge, payload-commit failure, or failed retained-state
publication quarantines the exact descriptor span and keeps its bitmap bits
unavailable. Advice remains best effort after successful publication and
cannot fail allocation. Neither transaction reads or writes payload bytes.
This adds no work to the common small-object allocation/free path. Platform
behavior and remaining sparse-hole policy are recorded in
[huge-page.md](huge-page.md).

## Verification

Focused GoogleTests cover the fixed maximum directory and arena layouts,
runtime atomic lock freedom, nonzero group bases, start hints, exact exhaustion
and recovery, stale-parent-negative fallback, shared unique claims, guarded
platform acquisition, multi-chunk local run selection, checked returns,
capacity bounds, nonempty retirement rejection, lifecycle publication, and
empty retirement. A 20,000-operation deterministic model checks bounded
multi-chunk allocation and return against independent page state. A stalled
lifecycle-page initializer test proves that another refill returns `SKIPPED`,
acquires from an independent metadata page, and later reuses the returned claim
without polling the stalled owner. Descriptor integration adds exact slab/run
publication, state/target commit failures, stalled descriptor initialization,
mask compaction, retirement ordering, and a 5,000-operation model. The complete
172-test development,
ASan+UBSan, and TSan suites pass, along with dependency-aware clang-tidy,
clang-format, the dependency-free minimal build, and MinGW Windows x64
cross-compilation.

The metadata transaction's existing fake-backend tests inject failure at every
commit/initializer/rollback edge. Arena integration injects descriptor
state-page and target-page commit failures and proves the unpublished logical
run returns to the same owner.

## Benchmark and footprint

Seven-repetition optimized WSL2 AArch64 medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| claim-directory select + return | 24.4 ns | 24.3 ns |
| ceiling empty-directory search | 937 ns | 461 ns |
| owner-local one-page allocate + return | 37.2 ns | 36.8 ns |
| owner-local 32-page allocate + return | 39.0 ns | 36.9 ns |

The directory result includes top-level selection, authoritative claim/return,
and advisory publication. Local results operate on an already-owned and
metadata-committed chunk; they include checked geometry and bitmap operations
but no VM or payload access. These are page-mechanism costs, not `malloc`
latency. The ceiling-empty case scans both bounded 512-word passes with no
authoritative group access. It is an exhausted/adversarial ceiling and makes
top-summary search optimization an explicit later target.

The new directory and arena executable sections are 4,624 bytes with GCC and
4,700 bytes with Clang. Including a small claim-group inspection helper, the
complete production archive grows from 25,400 to 30,976 text bytes with GCC and
from 27,656 to 33,488 with Clang. GCC and Clang AArch64 assembly for local page
allocation/return contains no atomic instruction, lock, VM call, or payload
access. Acquisition and retirement remain cold/out of line.

Raw commands, environment, coefficients of variation, object sizes, and
assembly notes are in
[`benchmark-results/2026-08-24-production-page-arena-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-page-arena-wsl2-aarch64.txt).

The 2026-08-31 retained free-chunk extension adds no arena, bitmap, TLS, or BSS
byte. Its ceiling is one 512-descriptor scan, descriptor-plane commitment when
needed, one 2-MiB payload commit, and one separately requested best-effort
advice call. With reclamation/reset excluded from timing, the complete fresh
transaction measures 1,412 ns wall / 1,395 ns CPU median across seven GCC
Release repetitions. This is a cold once-per-dense-chunk cost, not malloc
latency. Current comparison and footprint evidence is in
[`2026-08-31-small-dense-chunk-final-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-small-dense-chunk-final-comparison-wsl2-aarch64.txt)
and
[`2026-08-31-small-dense-chunk-acceptance-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-small-dense-chunk-acceptance-wsl2-aarch64.txt).

## Next boundary

The owner registry, abandoned-domain set, and compact
[owned-chunk manifest](owned-chunk-manifest.md) are integrated by stable-domain
recovery. Prepared medium uses the arena's isolated-chunk operations and
descriptor-before-bitmap retirement through the current slab mechanism.
Guarded manifest placement and payload commitment remain separate boundaries.
