# Phase 1 size-class and slab-shape mechanism

Date: 2026-08-24

Status: implemented production mechanism; no slab or VM allocation

## Scope and generated policy

This package promotes the C40 experiment into a generated, allocation-free C17
mechanism. It maps every request from 1 through 32 KiB to one of 40 classes and
provides the immutable shape data needed by later slab code. C40 is the
implementation baseline, not a public ABI: C44/C48 and a different small limit
remain policy competitors for workload benchmarks.

CMake owns the exact class list. It deterministically searches one through 32
4-KiB pages for classes below 32 KiB and one through 128 pages for the exact
32-KiB class. A candidate has at most 256 slots; the general ceiling is 128 KiB
and the upper-class exception is 512 KiB. The
score combines unused slab bytes, a 128-byte projected local/remote control
record, and eight dense-descriptor bytes per page. The formerly independent
page-count penalty is now zero: focused preload diagnostics found that wider
upper-class preparation removes repeated transitions without increasing Linux
RSS or faults for untouched pages. The selected C40 shapes all have zero tail
bytes. The first 39 range from one through 32 pages; the last uses 128 pages
and 16 slots. The decision and its Windows commit-
charge gate are in [small-shape-capacity.md](small-shape-capacity.md).

The generated immutable record is exactly 16 bytes:

```text
uint64_t final_word_mask
uint32_t reciprocal
uint16_t size_units        class size / 16
uint8_t  slot_count_minus_one
uint8_t  slab_pages
```

Forty records occupy 640 bytes. A separate generated 256-byte immutable map
holds one class ID per 128-byte request bucket. The complete generated policy
is therefore 896 logical bytes. Common 16-byte alignment, bitmap word count,
and shape ID are derived rather than repeated. The baseline shape ID equals the
class ID. C++ specialization tier is deliberately not allocator mechanism
data; the later C++ policy can select a measured subset without changing these
tables.

## Mapping and slot arithmetic

Requests through 128 bytes map with `(size - 1) >> 4`. The 129--256-byte and
257--512-byte tiers use 32-byte and 64-byte shifts respectively. Requests from
513 bytes through 32 KiB index the generated 128-byte-bucket map with
`(size - 1) >> 7`. Every class boundary in that range is 128-byte aligned, so
the byte entry is exact; there is no correction branch. The table is small
enough to occupy four 64-byte cache lines and replaces the longer `clz`/octave
dependency chain.

The unchecked inline helper requires `1 <= size <= 32768`; its checked wrapper
returns the invalid class sentinel for zero or a larger request. The
preload-oriented mapper maps zero to class zero. The production `malloc` entry
branches at the 32-KiB regime boundary, so no non-small TLS cursor or sentinel
lookup is performed. Only a true transition normalizes a zero-byte request.

Each record contains the generated ceiling Q32 reciprocal from the reciprocal
experiment. The original error proof applies to every non-power-of-two class,
whose slab remains at most 128 KiB. The enlarged 32-KiB class has an exact
power-of-two reciprocal, so `high32(offset * reciprocal)` remains the exact
slot quotient throughout its 512-KiB slab. Checked slot routing:

1. compares `uintptr_t` addresses before subtraction;
2. checks the unsigned offset against the slab extent;
3. obtains the bounded quotient with multiply-high;
4. requires an exact object start and an in-range slot.

`intptr_t` is intentionally not used: signed overflow would be undefined and
would make boundary arithmetic less safe. The normal future free path obtains
the class and slab anchor from the external page descriptor before applying
the unchecked bounded arithmetic.

## Validation

GoogleTest freezes the 40 sizes, selected page/slot shapes, 16-byte record,
640-byte record table, and 256-byte bucket map. It independently verifies every
bucket and exhaustively compares all 32,768 request sizes with the class
boundaries. It also checks every byte offset in every generated slab against
division. Exact slot starts, interior addresses, slab bounds, invalid IDs,
corrupt records, masks, native-width logarithm boundaries, and common alignment
are covered.

All 71 project tests pass in debug, ASan+UBSan, TSan, and the sanitized
experiment configuration. clang-format, dependency-aware clang-tidy, the
dependency-free minimal build, and MinGW Windows x64 cross-compilation pass.

## Benchmark, assembly, and footprint

Five-repetition WSL2 AArch64 release medians are:

| Primitive | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| random valid-size map | 1.24 ns | 1.18 ns |
| checked random map | 1.23 ns | 1.19 ns |
| constant 64-byte map | 0.288 ns | 0.287 ns |
| map and load shape record | 1.48 ns | 1.50 ns |
| bounded slot quotient | 0.639 ns | 0.671 ns |

These are mechanism regression baselines, not allocator throughput. The
constant-size operation disappears from the GCC AArch64 loop. Random mapping
inlines as arithmetic plus `clz`, with no call or class lookup table. Bounded
slot division lowers to `umull` and `lsr #32`.

The size-class object is 1,084 bytes with both compilers, including the
640-byte read-only table. Its out-of-line code and section overhead are
therefore 444 bytes. The whole current production core is 4,175 bytes with GCC
and 4,034 bytes with Clang as reported by `size`; those figures include
read-only data placed in the object `text` total.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-size-class-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-size-class-wsl2-aarch64.txt).

### Production mapper integration, 2026-09-02

An alternating A/B of the public mixed-small FIFO workload compared the former
arithmetic mapper with the compact map over nine 20-million-pair samples. The
map won every pair; its median was 5.258 ns/pair versus 5.496 ns/pair, a 4.3%
reduction. GCC/AArch64 DSO `.text` fell from 84,300 to 84,268 bytes. `.rodata`
grew from 1,614 to 1,878 bytes (256 table bytes plus section alignment), so the
net mapped read-only increase was 232 bytes. TLS and all mutable metadata were
unchanged. Raw samples and the copied-DSO method are in
[`2026-09-02-size-class-map-ab-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-size-class-map-ab-wsl2-aarch64.txt).

## Next boundary

Phase 1 is complete. VM, guarded geometry, lazy metadata commitment, and
hierarchical page/run mechanisms are recorded in [vm.md](vm.md),
[geometry-bootstrap.md](geometry-bootstrap.md),
[metadata-plane.md](metadata-plane.md), and
[page-bitmap.md](page-bitmap.md). The future slab layer must consume this class
package without adding ownership policy to it.
