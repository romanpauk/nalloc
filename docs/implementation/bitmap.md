# Phase 1 local and remote bitmap primitives

Date: 2026-08-25

Status: implemented production mechanism with bounded cached local slots;
slab ownership lifecycle is composed by later packages

## Scope and records

This package promotes the Phase 0A bitmap result into allocator-independent
C17 mechanisms. It maintains allocation state for one through 256 slab slots
without storing any state in payload pages.

The baseline records are independently placeable cache-line units:

```text
owner-local record, 64 bytes/aligned 64
  uint64_t free_words[4]
  uint16_t slot_count
  uint8_t  word_count
  uint8_t  nonempty_word_mask
  uint8_t  cached_count
  uint8_t  cached_slots[23]
  uint8_t  policy_padding[4]

remote-return record, 64 bytes/aligned 64
  _Atomic uint64_t returned_words[8]
```

The records are intentionally separate types. Packing two slab records into one
line is impossible because each type occupies and requires one full line. The
cached byte-sized IDs and backing bitmap represent one disjoint local free
set. Later slab policy uses the final four local bytes for one biased candidate-
chain page ID. Small slabs use only remote words zero through three; cold
validation requires words four through seven to remain zero. The complete
eight-word line is reused as the variable-slot slab returned-start map, so
no separate medium remote record is required. The cached representation adds
no mapped metadata because it reuses the existing owner-only cache line.

The remote type is opaque in C++. Its concrete C11 `_Atomic` representation is
defined only for C, so the project does not assume ABI or type equivalence with
`std::atomic<uint64_t>`. C++ tests and benchmarks obtain records from a C-only
fixture. Production slab metadata will likewise be created and operated on by
the C core.

## Local mechanism

Initialization derives one through four valid words and the final-word tail
mask from the immutable slot count. The normal allocation consume path is:

```c
count = cached_count;
if (count == 0) transition;
slot = cached_slots[--count];
cached_count = count;
```

The noinline transition owns the sole backing-summary test. A nonempty summary
extracts up to 23 IDs using `ctz` and clear-lowest-bit arithmetic, publishes the
complete batch, and consumes one; an empty summary reports the next lifecycle
transition. Callers do not preview and then repeat this test. Local return
pushes the ID while the cached stack has room. If it is full, return sets only
the new slot in the backing bitmap and repairs that word's summary transition
if needed. It never flushes or revisits the already cached IDs. Thus the
repeated allocation/return consume pair is a byte load, two byte stores, and
address-independent owner-local work with no bitmap RMW, atomic, runtime call,
or payload access.

Validating return, canonical validation, and population counting are cold/noinline.
Canonical state rejects an out-of-range count or slot, duplicate cached IDs,
and overlap between cached IDs and backing words. There is no `used` count;
availability is the cached count plus backing `popcount` on slow paths.

## Remote mechanism and ordering

A remote writer computes a word and bit from a descriptor-validated slot and
performs one release `atomic_fetch_or`. It neither reads nor writes the local
record. The owner drains each shape-valid word with an acquire
`atomic_exchange(..., 0)` and merges the result using ordinary local writes.

The reusable variable-unit drain has an additional empty-word specialization:
one relaxed load is an advisory gate before the exchange. If it observes zero,
the drain skips the cache-line-invalidating RMW. A racing or stale release OR
remains in the authoritative word for a later drain, so that observation cannot
authorize reuse. If it observes nonzero, the ordinary acquire exchange owns the
detached batch. This adds no summary metadata and remote free still performs
exactly one RMW.

For a drain racing a return, the exchange either consumes the returned bit or
the OR occurs after the exchange and leaves the bit pending for the next drain.
The release/acquire pair also publishes user writes before the owner can reuse a
drained slot. No sequentially consistent operation is used.

The validating return reports a duplicate already pending in the remote bitmap.
The validating drain reports overlap with either a cached or backing locally
available slot. These are diagnostics, not complete double-free detection:
detecting a duplicate
that spans a drain requires the later slab lifecycle/debug policy.

Packed four-word remote state remains the production baseline. The experimental
split-line alternative is deliberately absent; realistic allocator traces must
justify its additional 192 bytes per slab before it becomes a policy option.

## Validation

GoogleTest covers:

- bit masks, `ctz`, and `popcount` boundaries;
- all slot counts from 1 through 256 and every final-word mask;
- allocation/exhaustion/return for representative word boundaries;
- 100,000 deterministic random operations against an independent model;
- cached-batch consumption and full-stack return into the backing bitmap;
- corrupt cached count, out-of-range/duplicate IDs, and bitmap overlap;
- summary transitions and canonical-state rejection;
- pending duplicate and owner-overlap diagnostics;
- remote returns in every word and full drain;
- four concurrent producers racing an owner drain while release/acquire
  publishes side data.

The complete 440-test development, 439-test ASan+UBSan, and 439-test TSan suites
pass. Dependency-aware clang-tidy, clang-format, dependency-free Release, and
MinGW Windows x64 gates also pass. The remote record's 64-bit C11 atomics are
lock-free on the measured AArch64 host.

## Benchmark, assembly, and footprint

The original direct-bitmap checkpoint medians remain useful remote-operation
baselines. The current cached-local focused medians on the same WSL2 AArch64
host are:

| Primitive | GCC 16.2 median |
|---|---:|
| 64-slot batch allocate/return | 332.6 million pairs/s |
| 128-slot batch allocate/return | 294.7 million pairs/s |
| 192-slot batch allocate/return | 283.9 million pairs/s |
| 256-slot batch allocate/return | 282.3 million pairs/s |
| recycle one cached local slot | 1.93 ns |

The batch item is one allocation plus one return. These mechanism benchmarks
exclude pointer lookup, class mapping, TLS, payload address calculation, and
slab selection, so they are not `malloc`/`free` performance claims.

The local consume path uses ordinary byte loads/stores; `rbit`/`clz` and clear-
lowest-bit arithmetic occur only in the out-of-line batch transition. No atomic
or call appears on a cached hit. The out-of-line remote-return wrapper remains
one release RMW; the default
AArch64 toolchain selects its standard outline-atomic helper for CPU runtime
dispatch. Empty drain cost scales with the shape's word count rather than always
touching four remote words.

Cold/noinline validating and batch-transition paths avoid hot duplication. The
current production bitmap object contributes 2,632 executable bytes with GCC.
Records contribute no pointer, heap allocation, global context pool, additional
mapped bytes, or payload access.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-bitmap-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-bitmap-wsl2-aarch64.txt).
The cached-slot measurements and allocator comparison are recorded in
[`benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt).

## Next boundary

The generated C40 size-class/slab-shape package is now complete and recorded in
[size-class.md](size-class.md). Phase 2 should build the VM and page-range
mechanisms while continuing to keep bitmap state outside payload pages.
