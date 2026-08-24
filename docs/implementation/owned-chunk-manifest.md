# Owned-chunk manifest

Status: implemented and integrated through guarded stable-domain recovery,
2026-08-25

This slice serializes one quiesced owner-local page arena into immutable,
out-of-band state that a sole registry adopter can restore. Manifest
publication, abandoned-set discovery, root-first metadata readiness checks,
full external-state validation, rollback signaling, and registry reactivation
are now integrated by [owner-recovery.md](owner-recovery.md). Returned-run
draining and guarded placement are integrated by
[returned-run.md](returned-run.md) and [manifest-plane.md](manifest-plane.md).

## Stable-domain recovery

An owner token identifies a stable ownership domain, not a particular OS
thread. Live slab descriptors and medium-run records retain that token while a
thread exits, and remote frees continue to use its registry record through
`ABANDONED` and `ADOPTING`. Recovery therefore revives the same domain instead
of transferring its chunks into an unrelated active domain.

This avoids rewriting live descriptors, redirecting remote returns, and
changing each chunk lifecycle merely because the executing thread changes. The
registry's single `ABANDONED -> ADOPTING` CAS is the thread-ownership transfer.
Chunk lifecycle records remain exact `OWNED` stamps for the stable domain. The
existing per-chunk `ABANDONED`/`ADOPTING` mechanism remains available for a
future explicit cross-domain transfer protocol, but it is not required by this
baseline recovery path.

## Representation and footprint

One manifest is exactly one 64-byte cache line containing eight packed 64-bit
entries:

```text
[22: 0] chunk ID              23 bits (exact G16 ceiling)
[51:23] lifecycle generation  29 bits
[52]    descriptor-observed flag
[63:53] zero
```

Zero is the unused entry representation. Used entries are contiguous, chunk
IDs are unique and in geometry bounds, generation zero is rejected, and every
unused tail entry must remain zero. The page-arena cursor is policy-local and
restores to zero. The descriptor-observed mask is preserved because it records
which external descriptor chunk must be validated before retirement.

The record stores no pointer and no owner token. The registry slot selects the
manifest, while the registry generation prevents an old owner lifetime from
authorizing its contents. Sixty-four records fit exactly in one 4-KiB metadata
page. At the 4,095-domain ceiling the plane is 262,080 bytes. Each record is
independently cache-line isolated, and the arithmetic mapping now guards this
immutable/read-mostly plane independently from payload.

## Ownership and publication

The manifest contains ordinary, non-atomic words deliberately. Its protocol is:

1. The owner stops local allocation and mutation of its arena.
2. It structurally validates and writes all eight manifest words, including a
   zero tail.
3. Registry `ACTIVE -> ABANDONED` release-publishes the manifest.
4. Abandoned-set publication makes the stable registry slot discoverable.
5. The sole registry adopter's acquire transition observes the complete
   manifest and restores a private arena with the same owner token.

No reader may inspect a manifest before it owns the registry's `ADOPTING`
state, and the old owner never mutates it after publishing `ABANDONED`. The
manifest therefore needs no atomic entry, sequence counter, double buffer, or
reader retry. A failed registry abandonment exposes no readable manifest; a
later attempt overwrites all words. Republish of a shorter owner lifetime
clears stale trailing entries.

The recovery transaction validates the restored arena against the external
page bitmaps, descriptor pages, and exact `OWNED` lifecycle stamps before
publishing registry `ACTIVE`. On validation failure it restores the registry to
`ABANDONED` and republishes the level bit.

## Complexity and fast-path boundary

Publish and restore each visit at most eight entries. Canonical validation uses
at most 28 pair comparisons to reject duplicate chunk IDs. This is one fixed
eight-entry dimension, not nested independently growing input. These calls are
cold and out of line.

The mechanism performs no lock, atomic operation, allocation, VM call, tree,
hash lookup, stored-address access, or payload access. It adds nothing to local
allocation, local free, remote bitmap free, or medium remote-run publication.

## Verification and measured cost

Seven focused GoogleTests cover exact cache-line/page geometry, the full
eight-entry round trip, maximum chunk/generation packing, shorter-lifetime tail
clearing, registry release/acquire publication, reserved bits/holes/duplicates/
bounds, and failure output stability. The complete 211-test development suite
passes under development, ASan+UBSan, and TSan, along with dependency-aware
clang-tidy, clang-format, the dependency-free Release build, and MinGW Windows
x64 cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| publish full eight-chunk arena | 22.7 ns | 20.3 ns |
| restore full eight-chunk arena | 23.5 ns | 20.9 ns |
| publish + registry abandon/adopt + restore | 52.8 ns | 47.1 ns |

The new manifest object has 776/700 bytes of executable sections with
GCC/Clang. Extracting structural arena validation adds another 104/88 bytes to
the page-arena object. The complete archive is 43,128/47,268 text bytes, an
increase of 1,144/1,020 bytes over the abandoned-set checkpoint including
archive unwind-table accounting. AArch64 inspection shows bounded loops and
wide stores/copies only; the manifest object contains no atomic instruction or
payload dereference.

Raw commands, coefficients of variation, sizes, and assembly notes are in
[`benchmark-results/2026-08-24-owned-chunk-manifest-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-owned-chunk-manifest-wsl2-aarch64.txt).

## Next boundary

Detached returned-run validation and bitmap return are integrated in
[returned-run.md](returned-run.md), guarded run-head mapping is implemented in
[run-plane.md](run-plane.md), and guarded allocation/mapping of this manifest
is complete in [manifest-plane.md](manifest-plane.md).
