# Explicit-context large runtime

Date: 2026-08-25

Status: payload VM, retained-prefix, descriptor/head, and extent transactions
implemented through 1 GiB; public dispatch and final cutover remain

## Boundary

`nalloc_large_runtime` is a 24-byte read-only composer over the fixed geometry,
guarded large pool, and injected VM backend. The caller supplies a metadata
claimant token plus group/extent cursors; those are scheduling policy rather
than persistent runtime or per-thread state. The mechanism accepts every
nonzero size and power-of-two alignment representable by the generated zones,
through 1 GiB. Public regime routing decides whether using a large cell for a
smaller over-aligned request is worthwhile.

One generated zone extent remains the authoritative logical reservation. The
payload range contains only user bytes. One external 32-byte head records its
generation, exact request, retained committed prefix, alignment, NUMA fact, and
physical flags. Dense eight-byte descriptors route every requested page to that
head. The runtime adds no virtual region, payload metadata, or persistent
per-thread bytes.

## Allocation transaction

Allocation performs these ordered operations:

1. Validate context, claimant, cursors, size, alignment, and generated zone.
2. Acquire-claim one complete chunk-rounded extent with one authoritative bit.
3. Lazily prepare the anchor's large-head page and every requested descriptor
   page; a contender in transition is skipped rather than polled.
4. Acquire-release claim the head as `INITIALIZING` and read its exact retained
   physical prefix.
5. Validate that descriptors below that prefix are `RETAINED` and the remainder
   of the request is `UNUSED`. This exact ordered check is stronger than an
   aggregate fresh/mixed classification.
6. Commit only the uncommitted suffix. A retained request at or below the prior
   high-water mark makes no VM call.
7. Apply best-effort huge-page preference to complete huge-aligned subranges.
   Successful preference is retained as a physical-prefix fact and is not
   repeated until that prefix grows.
8. Publish one immutable `LARGE(anchor, COMMITTED[, ZEROED])` value across the
   requested descriptor range.
9. Release-publish the complete immutable head as `LIVE`, then return the
   arithmetic payload base.

`ZEROED` is published only when the whole committed prefix was fresh for this
lifetime. Growth above a retained prefix produces a zero suffix but not a
whole-request zero guarantee. Huge preference is a head-only physical fact;
descriptors carry only the flags needed for logical retirement and future
`calloc` routing.

Metadata preparation failure before head claim returns the extent only when the
commit-unit outcome is known retryable/skipped. An inaccessible or corrupt
metadata unit keeps the extent claimed. Failed payload commit has uncertain
partial-success semantics, so the exact descriptor range and head generation
become terminally quarantined and the extent remains unavailable. After a
successful payload commit, unexpected publication corruption also retains the
extent instead of guessing rollback state. The retain-first policy needs no
fallible decommit cleanup on allocation rollback; later physical reclamation is
a separate Phase 6 transaction.

## Free and retained reuse

Free maps the pointer to a ready live descriptor, reconstructs the anchor, and
rejects an interior pointer before changing head state. It then:

1. derives the immutable zone/group/extent route from the anchor chunk;
2. acquire-release claims `LIVE -> RETIRING`;
3. validates exact size, page count, alignment, zone, committed prefix, and
   descriptor flags;
4. validates and retires every requested descriptor to `RETAINED`;
5. release-publishes the authoritative extent bit;
6. release-publishes the head as `AVAILABLE`, clearing the zero guarantee while
   preserving committed-prefix and huge-preference facts.

Any thread may execute this transaction. There is no owner queue: the head CAS
selects exactly one winner, while losing duplicate frees reject without reading
fields that a later generation may rewrite. The valid free path performs no VM
call and does not read or write payload. Protected-payload tests cover both
same-thread and cross-thread free.

The extent release precedes final `AVAILABLE` publication. A racing claimant
that sees the short `RETIRING` window releases that extent and continues; it
does not wait. Under a valid lifetime the final transition cannot fail. If
external corruption makes it fail, the head is quarantined; a later claimant
can only consume and quarantine/skip the free extent bit, never publish user
memory from the malformed record.

## Ownership, ordering, and cost

The claimant exclusively mutates descriptors and immutable head fields while
the extent bit is clear. The head's one 64-bit state word and its group's claim
line are deliberately shared. Descriptor records are ordinary non-atomic data
but immutable while `LIVE`; legal pointer handoff supplies application-level
synchronization before cross-thread free.

Extent acquire/release orders one logical lifetime. Head acquire-release claims
exclude competing activators/retirers; release `LIVE`/`AVAILABLE` publication
orders complete ordinary fields. Metadata commit readiness uses the existing
release/acquire hierarchy. No sequentially consistent operation, lock,
spin/wait loop, tree, hash, allocation, or payload bookkeeping access is added.
VM commit may block in the OS and remains outside the lock-free progress claim.

Descriptor validation/publication/retirement is O(requested pages), bounded by
262,144 records. Metadata preparation is O(chunks), bounded by 512. Claim scans
at most 11/41/164 zone groups on G1/G4/G16. These are deliberate large slow-path
bounds and do not alter small or medium paths.

The runtime contributes a 24-byte read-only context and zero per-thread state.
The production runtime object is 2,200/2,384 text bytes with GCC/Clang. Exact
retained-prefix validation adds 156/188 bytes to the descriptor object. The
complete archive grows by 2,356/2,572 bytes to 94,744/106,407 text bytes.

## Verification and measurements

Focused GoogleTests cover context/request boundaries, exact retained-prefix
corruption, fresh allocate/free, suffix-only growth, shrink/reuse with zero
payload commits, interior and duplicate free, protected same/cross-thread free,
metadata commit failure, payload commit quarantine, and complete-subrange
huge-page advice, retry, and suppression of redundant calls. All 383 repository
tests pass in Debug, ASan/UBSan, and TSan builds. Dependency-aware clang-tidy,
clang-format, the dependency-free Release build, and MinGW Windows x64
cross-compilation also pass.

Seven-repetition optimized WSL2 AArch64 median CPU times for a complete retained
allocate+free lifecycle are:

| Requested pages | Bytes | GCC 16.2 | Clang 22.1 |
|---:|---:|---:|---:|
| 64 | 256 KiB | 317 ns | 350 ns |
| 256 | 1 MiB | 747 ns | 872 ns |
| 512 | 2 MiB | 1.15 us | 1.34 us |
| 8,192 | 32 MiB | 13.3 us | 17.1 us |
| 262,144 | 1 GiB | 423 us | 522 us |

The benchmark warms metadata and the retained payload prefix before timing. It
includes size-to-zone mapping, extent claim/release, exact prefix validation,
descriptor publication/retirement, and all four head transitions. It excludes
payload commit/faults, public dispatch, and application payload access.

At the two generated medium/large cutover candidates, same-build retained local
lifecycles measured as follows:

| Candidate | GCC medium / large | Clang medium / large |
|---:|---:|---:|
| 256 KiB | 328 / 317 ns | 377 / 350 ns |
| 1 MiB | 741 / 747 ns | 698 / 872 ns |

The 256-KiB result modestly favors large zones, while 1 MiB is compiler
dependent. This does not yet select the public threshold: medium allocations
can share unused pages in an owned chunk, whereas a large cell's stride is
dedicated virtual capacity. Mixed-lifetime RSS/page-density and contended claim
measurements remain necessary.

Commands, variability, scope, and footprint are in
[`benchmark-results/2026-08-25-large-runtime-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-large-runtime-wsl2-aarch64.txt).

## Next boundary

Run mixed-lifetime threshold and fragmentation sweeps for the 256-KiB and 1-MiB
candidates, including contended large-group cursors. Then freeze the generated
cutover and add prefixed C dispatch/usable-size semantics. Physical decommit,
pressure response, and retained-prefix shrink remain Phase 6 policy.
