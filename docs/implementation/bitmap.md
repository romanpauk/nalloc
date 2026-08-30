# Phase 1 local and remote bitmap primitives

Date: 2026-08-30

Status: implemented production mechanism with bounded cached/contiguous local slots;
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
  uint8_t  cached_slots[21]
  uint8_t  first_contiguous_slot
  uint8_t  contiguous_slot_count
  uint8_t  policy_padding[4]

remote-return record, 64 bytes/aligned 64
  _Atomic uint64_t returned_words[8]
```

The records are intentionally separate types. Packing two slab records into one
line is impossible because each type occupies and requires one full line. The
cached byte-sized IDs, one bounded contiguous slot sequence, and the backing
bitmap represent one disjoint local free set. Later slab policy uses the final
four local bytes for one biased reuse-queue page ID. Small slabs use only
remote words zero through three; cold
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
if (count != 0) {
    slot = cached_slots[--count];
    cached_count = count;
} else if (contiguous_slot_count != 0) {
    slot = first_contiguous_slot++;
    --contiguous_slot_count;
} else {
    transition;
}
```

The noinline transition owns the sole backing-summary test. A nonempty summary
selects the first nonempty word and measures its lowest contiguous slots. Four
or more slots are published as `{first,count}` and consumed with byte
arithmetic. A one-to-three-slot sequence enters a bounded fragmented fallback
that extracts at most 21 arbitrary IDs using `ctz` and clear-lowest-bit
arithmetic. An empty summary reports the next lifecycle transition. Callers do
not preview and then repeat this test. Local return pushes the ID while the
21-entry stack has room. If it is full, return sets only the new slot in the
backing bitmap and repairs that word's summary transition if needed. It never
flushes or revisits already consumable state.

The common one-object recycle remains the original byte-ID load/store path.
Contiguous FIFO/LIFO overflow pays one extra byte branch per allocation but no
per-slot `ctz` or repeated refill call. Both forms are address-independent
owner-local work with no atomic, runtime call, OS call, or payload access.

Validating return, canonical validation, and population counting are cold/noinline.
Canonical state rejects an out-of-range count or slot, a sequence that crosses
a word or shape boundary, duplicate/overlapping local representations, and
overlap with backing words. There is no `used` count; availability is cached
IDs plus contiguous slots plus backing `popcount` on slow paths.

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
- cached-ID and contiguous-sequence consumption;
- bounded batching of an adversarial alternating-bit backing bitmap;
- corrupt cached count, out-of-range/duplicate IDs, malformed contiguous
  sequences, and bitmap overlap;
- summary transitions and canonical-state rejection;
- pending duplicate and owner-overlap diagnostics;
- remote returns in every word and full drain;
- four concurrent producers racing an owner drain while release/acquire
  publishes side data.

The complete 422-test development, 421-test ASan+UBSan, and 421-test TSan
suites pass. Dependency-aware clang-tidy, clang-format, dependency-free GCC
Release, and MinGW Windows x64 cross-compilation also pass. The remote record's
64-bit C11 atomics are lock-free on the measured AArch64 host.

## Benchmark, assembly, and footprint

The original direct-bitmap checkpoint medians remain useful remote-operation
baselines. The current cached-local focused medians on the same WSL2 AArch64
host are:

| Primitive | GCC 16.2 median |
|---|---:|
| 64-slot batch allocate/return | 155 ns / 413.1 million pairs/s |
| 128-slot batch allocate/return | 352 ns / 363.8 million pairs/s |
| 192-slot batch allocate/return | 547 ns / 350.7 million pairs/s |
| 256-slot batch allocate/return | 745 ns / 343.5 million pairs/s |
| recycle one cached local slot | 1.93 ns |
| alternating 128-slot fragmented batch | 427 ns / 299.7 million pairs/s |

The batch item is one allocation plus one return. These mechanism benchmarks
exclude pointer lookup, class mapping, TLS, payload address calculation, and
slab selection, so they are not `malloc`/`free` performance claims.

The local consume path uses ordinary byte loads/stores; `rbit`/`clz` and clear-
lowest-bit arithmetic occur only in the out-of-line sequence/fragment
transition. No atomic or call appears on a cached or contiguous hit. The
out-of-line remote-return wrapper remains
one release RMW; the default
AArch64 toolchain selects its standard outline-atomic helper for CPU runtime
dispatch. Empty drain cost scales with the shape's word count rather than always
touching four remote words.

Cold/noinline validating and fragmented-transition paths avoid hot duplication.
The current production bitmap object contributes 2,524 executable bytes with
GCC and 2,464 with Clang, changes of +324 and +460 bytes from the starting
objects. Explicitly outlining the cold cached-word validator prevents Clang
from unrolling the 21-ID ceiling into the production instruction footprint.
Records contribute no pointer, heap allocation, global context pool, additional
mapped bytes, or payload access.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-bitmap-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-bitmap-wsl2-aarch64.txt).
The cached-slot measurements and allocator comparison are recorded in
[`benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt).
The current sequence, fragmented fallback, compiler footprint, and complete
allocator comparison are recorded in
[`2026-08-30-small-slot-sequence-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-slot-sequence-wsl2-aarch64.txt)
and
[`2026-08-30-preload-full-after-small-slots-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-preload-full-after-small-slots-wsl2-aarch64.txt).

## Next boundary

The generated C40 size-class/slab-shape package is now complete and recorded in
[size-class.md](size-class.md). Phase 2 should build the VM and page-range
mechanisms while continuing to keep bitmap state outside payload pages.
