# Phase 2 guarded geometry bootstrap

Date: 2026-08-24

Status: implemented production mechanism; only the bounded commit root is
committed eagerly

## Layout

The bootstrap reserves thirteen independent inaccessible virtual-memory regions
through the injected backend. Every usable address is derived from a
reservation handle; no absolute address is compiled into the allocator.
The published 544-byte layout also caches the native page size, queried
huge-page size, VM capability bits, and ordinary/large chunk boundary so cold
policy does not repeat an OS query or reinterpret profile policy. The boundary
uses prior tail padding, so the layout does not grow and needs no new
reservation.

| Region | Direct indexing unit | Bytes per unit |
|---|---:|---:|
| payload | payload byte | 1 |
| descriptor | payload page | 8 |
| owner-local slab control | payload page | 64 |
| shared remote-return control | payload page | 64 |
| page-run head/control | payload page | 32 |
| chunk page/control record | 512-page chunk | 128 |
| chunk lifecycle | 512-page chunk | 8 |
| owned-chunk manifest | owner-registry slot | 64 |
| owner registry | owner-registry slot | 64 |
| metadata commit state | governed native metadata page | 8 |
| run commit state | native run-record page | 8 |
| slab commit state | native local/remote-record page | 8 |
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
| manifest | 256 KiB |
| registry | 256 KiB |
| commit state | 70,276 KiB |
| run commit state | 256 MiB |
| slab commit state | 1 GiB |
| commit root | 140 KiB |

The large values are virtual reservations, not committed or resident memory.
Only the 140-KiB root is committed and initialized during bootstrap. The
run plane uses a third lazy level: its 256-MiB state region is governed by 512
KiB of records appended to the ordinary commit-state plane. Local and remote
slab shadows use a 1-GiB state region whose pages add 2 MiB to the ordinary
commit-state plane and one 4-KiB page to its root. G4 and G1 scale with page
count. A tested 64-KiB/G1 layout uses 128 MiB of descriptors, 1 GiB each of
local and remote state, 512 MiB of run records, 8 MiB of chunk state, 256 KiB
of lifecycle state, 256 KiB each of manifests and registry records, and one 64-KiB native
page each for primary commit state, run commit state, and root, plus a 256-KiB
slab commit-state reservation.

## Guards and publication

Each reservation contains an inaccessible leading and trailing guard. Metadata
uses one native page as its leading guard. For the 4-KiB large-zone geometry,
payload uses 1 GiB so the usable base supports every generated stride/alignment;
other native page sizes use one 512-page chunk. Guards belong to the reservation
handle but not the usable extent. This is inaccessible virtual slack, not
committed or resident memory.

Bootstrap commits only the root, initializes each of its eight-byte atomic
records, and publishes the layout only after all thirteen reservations,
geometry validation, root commit, and root initialization succeed. Every other
usable page remains inaccessible until its lifecycle transaction commits it.
Metadata and payload remain separately guardable/protectable; no `mprotect` toggling is
introduced on malloc/free paths.

The publication sequence is:

```text
empty layout
  -> reserve thirteen inaccessible guarded regions privately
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
alignment, exact first/last lifecycle, manifest, registry, primary-commit, and
run-commit, and slab-commit mappings, and the single eager root commit. They
inject root-commit failure, cleanup-
release failure, every partial reservation failure, fallback, and total profile
exhaustion. A real-backend smoke test bootstraps and releases G1.

The metadata-plane suite separately proves that no state record is accessed
until its root publication makes the state page accessible. See
[metadata-plane.md](metadata-plane.md) for concurrency, rollback, benchmark,
and footprint evidence.

## Updated bootstrap benchmark

Seven-repetition optimized WSL2 AArch64 medians for bootstrap plus release are:

| Profile | GCC 16.2 CPU | Clang 22.1 CPU |
|---|---:|---:|
| G16 | 49.0 us | 54.4 us |
| G1 | 29.4 us | 32.0 us |

Bootstrap remains one-time work: thirteen reserve/release pairs plus one root
commit and initialization. G16 initializes 140 KiB. A fresh G1 platform smoke run showed no
maximum-RSS increase over the empty GoogleTest process on this host. The
current geometry-bootstrap object is 4,772 bytes with GCC and 5,002 bytes with
Clang. Current commands and variability are in
[`benchmark-results/2026-08-25-slab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-slab-wsl2-aarch64.txt).

## Next boundary

The guarded planes and transaction are complete. Top-level claim-group
selection and the exclusive owner-local page arena are recorded in
[page-arena.md](page-arena.md). Descriptor publication and retirement are
recorded in [descriptor-publication.md](descriptor-publication.md). Guarded
run-head state, commitment, and resolution are recorded in
[run-head.md](run-head.md) and [run-plane.md](run-plane.md), while owner-
registry recovery is recorded in [owner-recovery.md](owner-recovery.md) and
[returned-run.md](returned-run.md). Guarded manifest placement and recovery
integration are recorded in [manifest-plane.md](manifest-plane.md).
Guarded owner-registry placement and token routing are recorded in
[registry-plane.md](registry-plane.md).
