# Phase 2 external descriptor publication

Date: 2026-08-24

Status: production slab-span mechanism. Exact page-run publication described in
historical passages below was removed; prepared medium publishes only a
run-start descriptor, 2026-08-26

## Boundary

This slice publishes and retires immutable dense page descriptors over a
logical run already reserved from an exclusively owned page-arena chunk. It
does not commit payload, create slab control records, implement remote return,
or expose a public allocation API.

Every baseline slab and medium run remains inside one 512-page chunk. Its dense
descriptor span is therefore at most 4 KiB and lies in one native descriptor
page on every supported platform. One existing skip-don't-wait metadata
transaction can make the complete span accessible before publication.

## Ownership and ordering

The descriptor-span mechanism validates geometry and encoding independently of
page policy. The page arena owns the logical-reservation rollback transaction.
The owning thread is the only writer of a live span; other chunks can share a
native metadata page but their 4-KiB descriptor blocks do not share cache
lines. Descriptors use ordinary loads and stores because they are initialized
before pointer publication and remain immutable while a legitimate free can
refer to them.

Publication is:

1. reserve an owner-local page run;
2. construct and validate the complete descriptor value;
3. ensure the one descriptor metadata page;
4. verify every target record is canonical `UNUSED` or `RETAINED`;
5. write the complete span;
6. publish the user pointer later in allocation policy.

`SKIPPED` or retryable metadata preparation occurs before any descriptor write
and can return the logical run to the same owner. Quarantined/uncertain
preparation retains the exact logical run. Invalid or already-live descriptor
contents are treated as corruption: the run remains unavailable rather than
clearing state whose ownership is uncertain.

Retirement validates the complete span against its anchor descriptor and the
owner-local bitmap before mutation. It then replaces every descriptor with
`RETAINED` when the immutable live flags record committed payload, otherwise
with `UNUSED`, and only afterward returns the logical pages. An unexpected
bitmap failure restores the descriptor span. A chunk that has ever published
descriptors cannot retire
until its complete chunk descriptor block is inactive (`UNUSED` or
`RETAINED`). Terminally `QUARANTINED` pages remain unavailable.

## Cost contract

- Existing dense cost: eight bytes per payload page; this slice adds no new
  global or per-allocation metadata.
- Arena footprint: remains 80 bytes by using one header byte as an eight-entry
  descriptor-observed mask.
- Publication/retirement ceiling: 512 descriptors and one native metadata
  transaction; no tree, hash, lock, polling, payload access, or multi-page VM
  loop.
- Small-object allocation/free: unchanged. Descriptor work belongs to slab
  creation/destruction and medium-run allocation/free slow paths.
- Metadata preparation uses the existing acquire/release commit lifecycle.
  Descriptor records themselves need no allocator atomic operation.

## Verification

Focused tests cover slab and medium-run encodings, 1/word/chunk boundaries,
invalid and mismatched spans, metadata failure rollback, a stalled initializer,
descriptor-before-bitmap retirement, empty-chunk gating, and a deterministic
random model. Optimized benchmarks cover 1, 8, 32, and 512 descriptor records;
GCC and Clang assembly and `.text` growth are explicit acceptance evidence.

The original 172-test development suite covered those cases. Current
integration additionally retains exact logical ownership after uncertain
descriptor commitment and tests fresh/retained/mixed/quarantined records. A
stalled descriptor initializer still cannot block publication on an independent
native page, and 5,000 deterministic mixed operations reconcile descriptors
with an independent availability model. See
[payload-state.md](payload-state.md) for current evidence.

## Benchmark and footprint

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | Records | GCC 16.2 | Clang 22.1 |
|---|---:|---:|---:|
| pure publish + retire | 1 | 10.1 ns | 9.03 ns |
| pure publish + retire | 8 | 15.9 ns | 14.4 ns |
| pure publish + retire | 32 | 32.3 ns | 30.9 ns |
| pure publish + retire | 512 | 477 ns | 481 ns |
| arena reserve + publish + retire + return | 1 | 74.0 ns | 74.2 ns |
| arena reserve + publish + retire + return | 8 | 79.2 ns | 79.5 ns |
| arena reserve + publish + retire + return | 32 | 95.6 ns | 95.3 ns |
| arena reserve + publish + retire + return | 512 | 572 ns | 577 ns |

The pure case operates on an already accessible metadata page. The arena case
includes bitmap reservation/return, descriptor construction, a warm two-level
metadata readiness check, mask bookkeeping, checked publication, and checked
retirement. Neither case touches payload. These are slab/run lifecycle costs,
not object `malloc/free` latency.

Descriptor-span executable sections are 1,552 bytes with GCC and 1,620 bytes
with Clang. The page-arena object is 4,084/4,132 bytes, and the complete
production archive is 34,620/37,400 bytes. Relative to the prior page-arena
checkpoint, this slice adds 3,644 bytes with GCC and 3,912 bytes with Clang,
including descriptor commit geometry, the bitmap range predicate, and arena
integration. GCC and Clang AArch64 assembly for pure publication/retirement and
the pre-existing local bitmap paths contains no atomic, VM, or payload access.

Raw environment, commands, coefficients of variation, geometry startup cost,
object sizes, and assembly notes are in
[`benchmark-results/2026-08-24-descriptor-publication-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-descriptor-publication-wsl2-aarch64.txt).

## Next boundary

The current owner registry and stable-domain recovery are implemented in
[owner-registry.md](owner-registry.md) and
[owner-recovery.md](owner-recovery.md). Prepared medium descriptor publication
and return are implemented in [unit-slab.md](unit-slab.md). Guarded manifest placement and recovery resolution are implemented in
[manifest-plane.md](manifest-plane.md).
