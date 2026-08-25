# Phase 1 compact IDs and geometry

Date: 2026-08-24

Status: implemented production mechanism; no allocator or page pool

## Scope

This package establishes the allocation-free C17 base on which later VM, slab,
and page-run mechanisms can depend. It adds:

- checked `size_t` and `uintptr_t` arithmetic;
- strong 32-bit page/chunk/owner IDs, 16-bit slot/chunk-page IDs, and an 8-bit
  class ID;
- explicit all-ones invalid sentinels;
- G16, G4, and G1 fixed-byte geometry profiles;
- address/page/chunk conversion helpers;
- a reusable dense shadow mapper parameterized by payload base and size,
  granule shift, shadow base, and entry size.

This package itself does not reserve virtual memory, encode page descriptors,
allocate pages, or expose malloc-family entry points. The later guarded
reservation mechanism is recorded in
[geometry-bootstrap.md](geometry-bootstrap.md). Configuration and validation
are out of line; known-valid conversions are static inline.

## Arithmetic contract

Addresses and byte offsets use unsigned `uintptr_t`. `intptr_t` would introduce
undefined behavior on signed overflow and cannot represent the full unsigned
address domain. Checked paths therefore compare an address with the half-open
payload range before subtracting the base, widen compact IDs before shifting or
multiplying, and reject overflow while configuring range ends and shadow sizes.

The descriptor hot path is:

```c
page_id    = (address - user_base) >> page_shift;
descriptor = descriptor_base + (uintptr_t)page_id * 8u;
```

The generic shadow mapper retains a dynamic entry size for reuse by other
runtime shadows. The allocator-specific descriptor helper fixes the scale at
eight, allowing the compiler to select a scaled add.

## Profiles and sentinels

Profile byte targets are 16 TiB, 4 TiB, and 1 TiB. For each target, the page
count is `target_bytes / native_page_size`, capped at `UINT32_MAX`. The cap
reserves `UINT32_MAX` as invalid rather than allowing a count of `2^32` that
cannot be represented in a 32-bit count.

Consequently, G16 with 4-KiB pages exposes `UINT32_MAX` valid pages and is one
4-KiB page short of 16 TiB. G16 with 16- or 64-KiB pages uses exactly `2^30` or
`2^28` page IDs and preserves the 16-TiB byte target. Chunks remain 512 native
payload pages. An 8-byte descriptor block for a chunk is always 4 KiB, but a
single native metadata page covers four chunks at 16 KiB and sixteen chunks at
64 KiB.

The final G16/4-KiB chunk is intentionally partial with 511 valid pages. Tests
cover this boundary so later chunk mechanisms cannot assume every final chunk
is full.

## Validation and generated code

GoogleTest covers arithmetic overflow, power-of-two alignment, half-open range
semantics, ID representation and type separation, every mapper granule in a
4-MiB model, all profile/page-size combinations for 4/16/64 KiB, range overlap,
the invalid sentinel, the final partial chunk, and address/page/descriptor
round trips.

The package passes GCC and Clang builds, dependency-aware clang-tidy and
clang-format, ASan+UBSan, TSan, the experiment sanitizer preset, a dependency-
free minimal build, and the MinGW Windows x64 cross-build. The release archive
has no undefined symbols, including no libc allocator dependency.

On WSL2 AArch64, GCC 16 emits `add x0, base, index, uxtw #3` for page ID to
descriptor and a variable shift plus add for page ID to address. Clang 22 emits
the equivalent scaled add. Checked address lookup retains the required bounds
branches because the benchmark feeds the geometry through runtime state.

## Initial benchmark and footprint record

Seven-repetition release medians on the current WSL2 AArch64 host are:

| Primitive | GCC 16.2 | Clang 22.1 | Meaning |
|---|---:|---:|---|
| descriptor from page ID | 0.633 ns | 0.598 ns | fixed eight-byte scale |
| checked address to descriptor | 1.02 ns | 1.17 ns | valid runtime inputs |
| shadow round-trip dependency chain | 3.24 ns | 5.04 ns | dynamic shadow plus dependent index/address recovery |
| page ID to address | 0.596 ns | 0.591 ns | runtime page shift and base add |

These are compiler/regression baselines, not allocator throughput claims. WSL2's
reported CPU frequency is unreliable, so comparisons should use the same host
and build conditions.

The out-of-line production archive is 895 bytes of `.text` with GCC and 874
bytes with Clang. GCC symbol sizes are 172 bytes for generic shadow
configuration, 40 for profile naming, 88 for target lookup, and 380 for geometry
configuration. Inline helper code appears only at its call sites.

Raw commands and measurements are in
[`benchmark-results/2026-08-24-core-geometry-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-core-geometry-wsl2-aarch64.txt).

## Next boundary

The generated, statically asserted 8-byte descriptor encoding is now complete
and recorded in [descriptor.md](descriptor.md). It uses this mapper without an
additional address index and contains no mutable occupancy state.

The geometry is now consumed by the transactional thirteen-region bootstrap in
[geometry-bootstrap.md](geometry-bootstrap.md), including the two-level lazy
metadata mapper in [metadata-plane.md](metadata-plane.md). The owner-local page
arena using those mappings is recorded in [page-arena.md](page-arena.md).
