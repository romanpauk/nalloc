# Lazy large-allocation metadata

Date: 2026-08-25

Status: lazy large-head plane and cross-chunk descriptor mechanism implemented;
payload VM composition and public routing remain

## Contract

This checkpoint connects the existing large head to the fixed geometry without
adding a virtual region, then makes large allocation descriptors span more than
one 2-MiB chunk. It remains mechanism-only: the caller owns the extent claim,
head transition, size-to-zone policy, payload VM transaction, retention choice,
and publication to the application.

The supported production dimensions are fixed for the current large profile:

- 4-KiB payload and metadata pages;
- a chunk-aligned 32-bit anchor page ID in the fixed large tail;
- 1 through 262,144 requested pages, or at most 1 GiB;
- at most 512 payload chunks and descriptor metadata pages;
- one 32-byte external head record and one eight-byte descriptor per requested
  payload page;
- no stored pointer or metadata in payload.

The medium run-plane adapter now rejects pages at or beyond the ordinary-prefix
boundary. The large-plane adapter rejects ordinary pages, non-anchor pages, and
non-4-KiB layouts. This makes it impossible for the two public adapters to
initialize the same native allocation-head page as different C record types.

## Head-plane commitment

`nalloc_large_plane_prepare` uses the existing page-indexed allocation-head
shadow, run commit-state plane, primary commit-state plane, and commit root. A
successful first touch may commit and initialize three native pages; subsequent
anchors reuse published ancestors. A contender that observes a transition in
progress returns `SKIPPED` and never waits. Uncertain VM work quarantines only
the exact commit unit and leaves the output pointer unchanged.

Every extent anchor is chunk aligned. Although one head metadata page contains
128 records, adjacent usable anchors are 512 payload-page IDs apart, or 16 KiB
apart in the dense 32-byte shadow. Independent live large heads therefore
cannot share a cache line. One live anchor commits a 4-KiB head page. This is
1.5625% of the smallest 256-KiB usable extent, or 0.195% of its 2-MiB virtual
stride. Sharing the existing shadow adds no virtual reservation.

`nalloc_large_plane_resolve` is arithmetic and non-mutating. It acquire-checks
all three readiness records before returning the head address, so it never
accesses an uncommitted child metadata page.

## Cross-chunk descriptors

Preparation divides the requested range into at most 512 chunk-local pieces
and reuses `nalloc_descriptor_span_prepare` for each piece. All descriptor
metadata pages are prepared before any ordinary descriptor access. At the
1-GiB ceiling this is 512 bounded skip-don't-wait transactions; a cold geometry
may perform 512 descriptor-page commits plus two commit-state-page commits.
Already-ready pages require no VM work.

Publication first validates that every requested descriptor is `UNUSED` or
`RETAINED`, then writes the same canonical `LARGE(anchor, flags)` value to the
complete range. Retirement first validates an exact live match across the
complete range, then replaces it with `RETAINED` when the live descriptor says
committed or `UNUSED` otherwise. Corruption cannot cause a partial mutation.
Fresh/retained/mixed capture and exact free-range quarantine are separate
operations for the later payload transaction.

A live descriptor contains the anchor but deliberately omits page count. Free
will resolve the head from that anchor and obtain exact requested/committed
lengths from the generation-owned head fields. `resolve_live` first
acquire-proves the pointer's descriptor metadata page accessible, then accepts
only a canonical `LARGE` descriptor. No descriptor operation reads or writes
payload.

The intended composed order is:

```text
allocate
  extent claim
  head-page prepare
  every descriptor-page prepare
  head INITIALIZING claim
  free-state capture and payload VM transaction
  descriptor publication
  head LIVE publication
  return pointer

free
  descriptor resolve -> anchor
  head resolve and LIVE -> RETIRING claim
  exact pointer/length validation
  descriptor retirement and physical policy
  extent release publication
  head AVAILABLE publication
```

The head transition and claimed extent provide exclusive descriptor mutation.
Descriptor records are immutable during a live lifetime and need no atomic
RMW. Metadata commitment has its existing release/acquire publication. A valid
cross-thread pointer handoff supplies the application-level synchronization
before free; duplicate free and use-after-free remain invalid application
behavior.

## Failure ownership and complexity

`SKIPPED` or retryable preparation leaves every descriptor unchanged. Earlier
metadata pages that became `READY` remain reusable. A quarantined head or
descriptor commit unit makes that extent unusable; the later runtime keeps its
authoritative extent bit claimed rather than repeatedly selecting it. Once all
metadata is ready, publication and retirement contain no OS call and no
remaining fallible step after their validation pass.

Descriptor work is O(requested pages), bounded by 262,144 records. Preparation
is O(chunks), bounded by 512. Both bounds are deliberate large-regime costs and
do not affect slab or medium fast paths. The mechanism adds no persistent
per-thread state and no new metadata reservation.

## Verification and measured cost

Ten focused GoogleTests cover all three lazy head levels, stalled-publication
skipping, type-boundary rejection, cross-chunk publication/resolve/retirement,
failure on a later descriptor page without mutation, mixed/corrupt state, and
the complete 1-GiB
ceiling. The ceiling test prepares 512 descriptor pages and transitions all
262,144 records.
All 371 repository tests pass in Debug, ASan/UBSan, and TSan builds. The
dependency-free Release build, MinGW Windows x64 cross-build,
dependency-aware clang-tidy, and clang-format also pass.

Seven-repetition Release medians on WSL2 AArch64 are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| ready large-head resolve | 17.7 ns | 16.5 ns |
| publish + retire 64 pages | 94.5 ns | 107 ns |
| publish + retire 512 pages | 807 ns | 941 ns |
| publish + retire 513 pages | 790 ns | 899 ns |
| publish + retire 8,192 pages | 10.3 us | 12.3 us |
| publish + retire 262,144 pages | 338 us | 395 us |

The descriptor cycle includes four complete metadata passes: free-state
validation and publication, then exact-live validation and retirement. The
ceiling sustains about 776/663 million descriptor records per second. It does
not include extent/head transitions, payload VM work, faults, or public
dispatch.

The large-plane and large-descriptor objects contribute 604+1,792 bytes with
GCC and 708+1,932 bytes with Clang. Explicit medium/large type-boundary checking
adds 100/180 bytes to the existing run-plane object. The complete core archive
grows by 2,496/2,820 bytes to 92,388/103,835 text bytes. Commands and raw output
are in
[`benchmark-results/2026-08-25-large-metadata-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-large-metadata-wsl2-aarch64.txt).

## Next boundary

The next checkpoint composes extent claim, metadata preparation, head lifetime,
payload commit/retention, descriptor publication, and extent release into one
large runtime transaction. Failure injection must cover every metadata and VM
publication point, including cleanup failure. Huge-page preference applies
only to complete committed subranges and remains non-authoritative advice.
