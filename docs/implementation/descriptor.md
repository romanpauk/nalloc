# Phase 1 page descriptor encoding

Date: 2026-08-24

Status: encoding and bounded external publication/retirement implemented

## Scope and invariants

This package implements the dense eight-byte record found arithmetically by the
shadow mapper. It contains only immutable routing and classification data:

- allocation kind;
- slab class, chunk-local anchor, owner, shape, and immutable flags;
- medium-run head page, exact inline page count, and immutable flags;
- large-extent head page and immutable flags.

It contains no occupancy bitmap, free count, linked-list pointer, remote-return
state, or payload address. Checked construction happens before publication;
inline extraction is the intended free-path mechanism after kind dispatch.
Publication and retirement synchronization are implemented separately in
[descriptor-publication.md](descriptor-publication.md), keeping this encoding
allocator-policy neutral.

## Generated layout

CMake derives cumulative shifts and masks from field widths and refuses to
configure unless both variants consume exactly 64 bits. The generated header is
included by a plain C17 wrapper containing compile-time size and coverage
assertions. Numeric encoding tests prevent a layout change from occurring as an
incidental generator edit. C bitfields are not used because their allocation
order and ABI are implementation-defined.

```text
SLAB
  bits  0..3   kind = 1
  bits  4..9   class ID
  bits 10..18  chunk-local anchor page
  bits 19..50  owner token
  bits 51..57  shape ID
  bits 58..63  immutable flags

PAGE_RUN
  bits  0..3   kind = 2
  bits  4..35  head page ID
  bits 36..55  exact nonzero page count
  bits 56..63  immutable flags

LARGE
  bits  0..3   kind = 3
  bits  4..35  head page ID
  bits 36..55  zero/reserved
  bits 56..63  immutable flags
```

`UNUSED` is canonical all-zero storage, which makes newly zeroed metadata pages
useful without an initialization sweep. `INTERNAL_GUARD` is canonical raw value
four. Kinds 5 through 15 are invalid.

The 20-bit medium count supports up to 1,048,575 pages, well beyond the planned
medium regime. A large descriptor deliberately requires a zero count: its
external head record remains the sole size/mapping authority, avoiding two
values that could disagree.

The slab anchor uses `nalloc_chunk_page_id`, a strong 16-bit type distinct from
both a global page ID and a slot ID. Its checked encoder accepts only values
0..511. Reconstructing a global slab anchor clears the reference page's low nine
bits and inserts this local ID. The checked geometry helper also rejects local
pages beyond the final partial G16 chunk.

## Validation

GoogleTest verifies:

- `sizeof(nalloc_page_descriptor) == 8` in C and C++;
- generated masks cover each 64-bit layout and never overlap;
- fixed numeric encodings for one slab and one page run;
- boundary combinations for every field;
- output remains unchanged after rejected construction;
- owner/page sentinels, page-run zero/overflow, large reserved bits, and unknown
  kinds are structurally noncanonical;
- 100,000 deterministic randomized slab routing round trips;
- global reconstruction for ordinary and final-partial chunks.

All 55 project tests pass in release, debug, ASan+UBSan, TSan, and the experiment
sanitizer configuration. clang-format, dependency-aware clang-tidy, the
dependency-free minimal build, and MinGW Windows x64 cross-compilation pass.
The release archive has no undefined symbols.

## Assembly, benchmark, and footprint

Seven-repetition WSL2 AArch64 release medians are:

| Primitive | GCC 16.2 | Clang 22.1 | Included work |
|---|---:|---:|---|
| slab route | 2.01 ns | 2.00 ns | kind, class, local anchor, full anchor reconstruction, owner |
| page-run route | 1.99 ns | 2.00 ns | kind, full anchor, page count |
| structural slab validation | 1.00 ns | 1.15 ns | out-of-line canonicality call |

These are regression baselines, not allocator throughput. The slab loop includes
four benchmark output barriers. GCC emits `and`, two `ubfx` operations, `orr`
for full anchor reconstruction, and `lsr` for owner extraction. Clang uses
equivalent `and`/`ubfx`/`bfxil`/`lsr` operations. Neither route performs a
data-dependent metadata lookup or payload access after the descriptor value is
loaded.

The incremental descriptor object contributes 528 bytes of `.text` with GCC
and 504 bytes with Clang. The whole current production archive is 1,423 bytes
with GCC and 1,378 bytes with Clang. Constructors and structural validation are
out of line; extraction helpers contribute code only where used.

Raw results are in
[`benchmark-results/2026-08-24-descriptor-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-descriptor-wsl2-aarch64.txt).

## Next boundary

The allocation-free local and C11 atomic bitmap package is now complete and
recorded in [bitmap.md](bitmap.md). It keeps owner-local and remote state in
separately placeable records without changing this dense descriptor. The
generated size-class and slab-shape mechanism is also complete and recorded in
[size-class.md](size-class.md). The Phase 2 lock-free chunk-ownership and
owner-local page-arena boundary now has its first production claim leaf in
[chunk-claim.md](chunk-claim.md) and its lifecycle/owner word in
[chunk-lifecycle.md](chunk-lifecycle.md), with commit-unit mapping in
[metadata-plane.md](metadata-plane.md). Exclusive page-arena access is
recorded in [page-arena.md](page-arena.md), and bounded slab/run publication is
recorded in [descriptor-publication.md](descriptor-publication.md). Standalone
run-head state is recorded in [run-head.md](run-head.md); guarded mapping,
registry publication, and the local slab mechanism remain. See
[the roadmap](../roadmap.md#5-phase-2-vm-and-page-run-mechanisms).
