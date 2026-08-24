# Phase 2 guarded geometry bootstrap

Date: 2026-08-24

Status: implemented production mechanism; no metadata or payload pages committed

## Layout

The geometry bootstrap reserves six independent inaccessible virtual-memory
regions through the injected VM backend. Every usable address is derived from a
reservation handle; no absolute address is compiled into the allocator.

| Region | Direct indexing unit | Bytes per unit |
|---|---:|---:|
| payload | payload byte | 1 |
| descriptor | payload page | 8 |
| owner-local slab control | payload page | 64 |
| shared remote-return control | payload page | 64 |
| page-run head/control | payload page | 32 |
| chunk page/control record | 512-page chunk | 128 |

The record sizes are fixed geometry constants. Page-indexed records use a
scaled add. Chunk records are grouped in sets of 256, with each 32-KiB record
block rounded to a native-page boundary before local `chunk_id & 255`
indexing. The bootstrap creates no table, tree, hash, or payload header.

With 4-KiB native pages, G16 exposes `UINT32_MAX` payload pages and reserves
these usable extents:

| Region | Usable reservation |
|---|---:|
| payload | 16 TiB minus 4 KiB |
| descriptor | 32 GiB |
| owner-local | 256 GiB |
| remote | 256 GiB |
| run | 128 GiB |
| chunk | 1 GiB |

The metadata total is about 673 GiB of virtual address space. It is not
committed or resident memory. G4 and G1 scale page-indexed regions with their
page counts. Sizes are rounded up to the native page size, which matters for
the final partial G16 chunk and on larger-page systems. A tested 64-KiB/G1
layout reserves 128 MiB of descriptors, 1 GiB each of local and remote state,
512 MiB of run state, and 8 MiB of chunk state. The chunk record grew from the
bootstrap checkpoint's provisional 64 bytes when the page bitmap was
implemented. The later page-pool grouping adds native-page padding on 64-KiB
systems so independent chunk-ownership groups do not share a commit unit; see
[page-pool.md](page-pool.md).

## Guards and alignment

Each reservation contains an inaccessible leading guard and one trailing
native-page guard. Metadata regions use one native page as the leading guard.
The payload leading guard is one 512-page chunk, so the usable payload base
remains chunk-aligned even when the backend returns only the requested
alignment. The guards are part of the reservation handle but excluded from the
usable base and byte count.

The backend reserve operation produces inaccessible mappings. Bootstrap never
calls commit or protect, so ordinary allocator code cannot touch either payload
or metadata until a later lifecycle mechanism explicitly commits selected
pages. Metadata and payload are separate mappings and remain independently
protectable. No `mprotect` toggling is introduced on allocation/free paths.

## Transaction and fallback

Bootstrap tries the requested profile followed by each smaller profile in
numeric order: G16, G4, then G1 when G16 is preferred. A profile becomes visible
only after all six reservations succeed and the geometry validates. Partial
profiles are released in reverse order before the next attempt. Only address-
space exhaustion and generic system mapping failures trigger a smaller-profile
retry; invalid or unsupported configurations return immediately.

Release failure is treated as an ownership event, not hidden. Successfully
released handles are cleared, while any unreleased reservation remains in the
output layout as a cleanup-only handle. Geometry is kept zero so the partial
layout cannot be used. The caller retries `nalloc_geometry_layout_release` and
bootstrap does not attempt a fallback while an old reservation remains live.
Bootstrapping into a layout that already owns a reservation is rejected.

This protocol gives later initialization a clear publication boundary:

```text
empty layout
  -> reserve six inaccessible regions privately
  -> validate arithmetic geometry
  -> publish complete layout
```

Descriptor contents, page-pool summaries, and allocator-global publication
remain later steps. They must follow the same rule: initialize external state
before making payload available.

## Verification

GoogleTest uses a synthetic VM with large integer-only address ranges. Tests
freeze the G16/4-KiB and G1/64-KiB sizes, verify every guard and alignment,
assert that bootstrap makes no commit call, inject partial reservation failure,
verify reverse rollback and G4 fallback, exhaust all profiles, and inject a
rollback release failure followed by successful cleanup. A platform smoke test
reserves and releases G1 with the real backend and skips when the process address
space cannot host it.

At this package checkpoint the complete development suite contained 81 tests.
The package also passed
ASan+UBSan, TSan, the experiment sanitizer build, dependency-aware clang-tidy,
clang-format, a dependency-free minimal build, and MinGW Windows x64
cross-compilation.

A fresh-process `/usr/bin/time -v` comparison reported the same 4,072-KiB
maximum RSS for an empty GoogleTest selection and for the real G1 bootstrap,
with 157 versus 155 minor faults and no major faults. This supports the expected
no-eager-RSS property on this Linux host, but later committed-shadow benchmarks
must measure steady-state metadata RSS directly.

## Benchmark and footprint

Seven-repetition WSL2 AArch64 release medians for a complete six-region
bootstrap plus release are:

| Profile | GCC 16.2 CPU | Clang 22.1 CPU |
|---|---:|---:|
| G16 | 16.8 us | 19.7 us |
| G1 | 17.1 us | 21.2 us |

This is one-time initialization dominated by mapping operations, not an
allocation-path result. Address-layout and VMA behavior introduce variability;
the GCC G16 sample in particular had outliers. Profile size has little effect
because the operation count is fixed and no pages are committed or touched.

Cold/noinline transaction helpers bound compiler expansion. The bootstrap
object is 1,698 bytes with GCC and 1,882 bytes with Clang. Refactoring profile
dimension calculation added 176 and 160 bytes respectively to the geometry
object. At this package checkpoint the complete production core was 8,688 bytes
with GCC and 9,183 bytes with Clang as reported by `size`. This is a historical
code-footprint baseline; later mechanism totals are recorded in their own
implementation notes.

Raw commands and measurements are in
[`benchmark-results/2026-08-24-production-geometry-bootstrap-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-geometry-bootstrap-wsl2-aarch64.txt).

## Next boundary

The independently modeled chunk bitmap/run mechanism is now recorded in
[page-bitmap.md](page-bitmap.md), and its hierarchical selection layer is
recorded in [chunk-directory.md](chunk-directory.md). The first production
lock-free chunk-claim leaf is recorded in [chunk-claim.md](chunk-claim.md), and
its lifecycle/owner word is recorded in
[chunk-lifecycle.md](chunk-lifecycle.md); the standalone commit lifecycle is
recorded in [metadata-commit.md](metadata-commit.md). The next Phase 2 boundary
adds the independently guarded lifecycle/commit-state mappings, VM transaction,
and exclusive owner-local page arena, replacing the locked reference in
[page-pool.md](page-pool.md).
Descriptor publication and retirement follow that replacement.
