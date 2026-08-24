# Phase 2 guarded geometry bootstrap

Date: 2026-08-24

Status: implemented production mechanism; only the bounded commit root is
committed eagerly

## Layout

The bootstrap reserves nine independent inaccessible virtual-memory regions
through the injected backend. Every usable address is derived from a
reservation handle; no absolute address is compiled into the allocator.

| Region | Direct indexing unit | Bytes per unit |
|---|---:|---:|
| payload | payload byte | 1 |
| descriptor | payload page | 8 |
| owner-local slab control | payload page | 64 |
| shared remote-return control | payload page | 64 |
| page-run head/control | payload page | 32 |
| chunk page/control record | 512-page chunk | 128 |
| chunk lifecycle | 512-page chunk | 8 |
| metadata commit state | governed native metadata page | 8 |
| metadata commit root | commit-state native page | 8 |

Page-indexed records use scaled adds. Chunk records are grouped in sets of 256;
each 32-KiB block is rounded to a native-page boundary before local
`chunk_id & 255` indexing. Lifecycle records are dense. Commit-state and root
records are described in [metadata-plane.md](metadata-plane.md). No table,
tree, hash, stored pointer, or payload header is created.

At G16 with 4-KiB native pages, `UINT32_MAX` payload pages produce:

| Region | Usable reservation |
|---|---:|
| payload | 16 TiB minus 4 KiB |
| descriptor | 32 GiB |
| owner-local | 256 GiB |
| remote | 256 GiB |
| run | 128 GiB |
| chunk | 1 GiB |
| lifecycle | 64 MiB |
| commit state | 66.125 MiB |
| commit root | 136 KiB |

The large values are virtual reservations, not committed or resident memory.
Only the 136-KiB root is committed and initialized during bootstrap. The
increase from the earlier 8-KiB root adds arithmetic commit ownership for all
8,388,608 possible descriptor pages at G16; their 64-MiB state plane remains
reserved and lazy. G4 and G1 scale with page count. A tested 64-KiB/G1 layout
uses 128 MiB of descriptors, 1 GiB each of local and remote state, 512 MiB of
run state, 8 MiB of chunk state, 256 KiB of lifecycle state, and one 64-KiB
native page each for commit state and root.

## Guards and publication

Each reservation contains an inaccessible leading and trailing guard. Metadata
uses one native page as its leading guard. Payload uses one 512-page chunk so
the usable base stays chunk-aligned. Guards belong to the reservation handle
but not the usable extent.

Bootstrap commits only the root, initializes each of its eight-byte atomic
records, and publishes the layout only after all nine reservations, geometry
validation, root commit, and root initialization succeed. Every other usable
page remains inaccessible until its lifecycle transaction commits it. Metadata
and payload remain separately guardable/protectable; no `mprotect` toggling is
introduced on malloc/free paths.

The publication sequence is:

```text
empty layout
  -> reserve nine inaccessible guarded regions privately
  -> validate arithmetic geometry
  -> commit and initialize bounded commit root
  -> publish complete layout
```

## Failure and fallback

Bootstrap tries the requested profile and each smaller profile in numeric
order. A partial profile is released in reverse order before fallback.
Mapping, root-commit, or root-initialization failure clears geometry before
cleanup, so no caller can use an incomplete layout.

Release failure is an explicit ownership event. Successfully released handles
are cleared; an unreleased reservation remains as a cleanup-only handle. The
caller retries `nalloc_geometry_layout_release`, and bootstrap does not overlap
a fallback profile with reservations whose cleanup is uncertain. This applies
also when the root commit may have partially changed VM state: release of the
whole private reservation is the cleanup authority.

## Verification

The synthetic-VM tests freeze G16/4-KiB and G1/64-KiB sizes, every guard and
alignment, exact first/last lifecycle and commit-hierarchy mappings, and the
single eager root commit. They inject root-commit failure, cleanup-release
failure, every partial reservation failure, fallback, and total profile
exhaustion. A real-backend smoke test bootstraps and releases G1.

The metadata-plane suite separately proves that no state record is accessed
until its root publication makes the state page accessible. See
[metadata-plane.md](metadata-plane.md) for concurrency, rollback, benchmark,
and footprint evidence.

## Updated bootstrap benchmark

Seven-repetition optimized WSL2 AArch64 medians for bootstrap plus release are:

| Profile | GCC 16.2 CPU | Clang 22.1 CPU |
|---|---:|---:|
| G16 | 40.8 us | 45.0 us |
| G1 | 23.2 us | 25.6 us |

This is one-time initialization dominated by nine reserve/release pairs plus
one root commit and initialization, not an allocation-path result. G16 now
initializes 136 KiB rather than 8 KiB of root records; this is the measured
startup cost of descriptor commit ownership. A fresh G1 platform smoke run
showed no maximum-RSS increase over the empty GoogleTest process on this host.
The current geometry-bootstrap object is 2,928 bytes with GCC and 3,053 bytes
with Clang.
Historical six-region/no-commit results remain in the older raw baseline; the
updated command and results are recorded with the metadata-plane checkpoint.

## Next boundary

The guarded planes and transaction are complete. Top-level claim-group
selection and the exclusive owner-local page arena are recorded in
[page-arena.md](page-arena.md). Descriptor publication and retirement are
recorded in [descriptor-publication.md](descriptor-publication.md). Standalone
run-head state is recorded in [run-head.md](run-head.md); guarded run-shadow
commitment remains, while owner-registry recovery is recorded in
[owner-recovery.md](owner-recovery.md) and [returned-run.md](returned-run.md).
