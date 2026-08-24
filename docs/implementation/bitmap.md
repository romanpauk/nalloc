# Phase 1 local and remote bitmap primitives

Date: 2026-08-24

Status: implemented production mechanism; no slab ownership lifecycle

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
  reserved owner-only bytes

remote-return record, 64 bytes/aligned 64
  _Atomic uint64_t returned_words[4]
  reserved shared bytes
```

The records are intentionally separate types. Packing two slab records into one
line is impossible because each type occupies and requires one full line. The
unused local bytes are reserved for later owner-only density/list state; the
unused remote bytes may hold later shared lifecycle notification. Those fields
do not yet have semantics.

The remote type is opaque in C++. Its concrete C11 `_Atomic` representation is
defined only for C, so the project does not assume ABI or type equivalence with
`std::atomic<uint64_t>`. C++ tests and benchmarks obtain records from a C-only
fixture. Production slab metadata will likewise be created and operated on by
the C core.

## Local mechanism

Initialization derives one through four valid words and the final-word tail
mask from the immutable slot count. Allocation is an inline owner-only path:

```c
word = ctz(nonempty_word_mask);
bits = free_words[word];
bit = ctz(bits);
free_words[word] = bits & (bits - 1);
if (free_words[word] == 0) {
  nonempty_word_mask &= ~(1U << word);
}
```

Local return sets the corresponding ordinary bit and summary bit. Neither path
contains an atomic, counter, call into the runtime, or payload access. Checked
return, canonical validation, and population counting are cold/noinline. There
is no `used` count; availability is derived with `popcount` when a slow path
needs it.

## Remote mechanism and ordering

A remote writer computes a word and bit from a descriptor-validated slot and
performs one release `atomic_fetch_or`. It neither reads nor writes the local
record. The owner drains each shape-valid word with an acquire
`atomic_exchange(..., 0)` and merges the result using ordinary local writes.

For a drain racing a return, the exchange either consumes the returned bit or
the OR occurs after the exchange and leaves the bit pending for the next drain.
The release/acquire pair also publishes user writes before the owner can reuse a
drained slot. No sequentially consistent operation is used.

The checked return reports a duplicate already pending in the remote bitmap.
The checked drain reports overlap with an already locally available slot. These
are diagnostics, not complete double-free detection: detecting a duplicate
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
- summary transitions and canonical-state rejection;
- pending duplicate and owner-overlap diagnostics;
- remote returns in every word and full drain;
- four concurrent producers racing an owner drain while release/acquire
  publishes side data.

All 65 project tests pass in debug, ASan+UBSan, and TSan builds. The production
core also passes dependency-aware clang-tidy, clang-format, a dependency-free
release build, and MinGW Windows x64 cross-compilation. The remote record's
64-bit C11 atomics are lock-free on the measured AArch64 host.

## Benchmark, assembly, and footprint

Seven-repetition WSL2 AArch64 release medians are:

| Primitive | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| 64-slot batch allocate/return | 218.6 million pairs/s | 209.9 million pairs/s |
| 256-slot batch allocate/return | 249.0 million pairs/s | 237.0 million pairs/s |
| recycle one local slot | 6.01 ns | 5.38 ns |
| uncontended remote return | 2.10 ns | 2.02 ns |
| empty drain, one word | 5.25 ns | 5.26 ns |
| empty drain, four words | 8.82 ns | 8.74 ns |
| return + four-word drain + local allocate | 12.8 ns | 13.1 ns |

The batch item is one allocation plus one return. These mechanism benchmarks
exclude pointer lookup, class mapping, TLS, payload address calculation, and
slab selection, so they are not `malloc`/`free` performance claims.

GCC and Clang inline local allocation into the benchmark using ordinary loads,
stores, shifts, `rbit`/`clz`, and clear-lowest-bit arithmetic. No atomic or call
appears in that local state transition. The out-of-line remote-return wrapper
is 40 bytes with both compilers and lowers to one release RMW; the default
AArch64 toolchain selects its standard outline-atomic helper for CPU runtime
dispatch. Empty drain cost scales with the shape's word count rather than always
touching four remote words.

Cold/noinline checked paths avoid duplication. The production bitmap object
contributes 1,668 bytes of `.text` with GCC and 1,572 bytes with Clang. The
whole current production archive is 3,091 bytes with GCC and 2,950 bytes with
Clang. Records contribute no pointer, heap allocation, global context pool, or
payload access.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-bitmap-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-bitmap-wsl2-aarch64.txt).

## Next boundary

The remaining Phase 1 package should generate and statically verify the selected
C40 size-class and slab-shape table, mapper, tail masks, and reciprocal data.
It should consume these bitmap word/mask primitives without implementing slab
or VM allocation.
