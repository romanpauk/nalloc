# Lock-free registry slot pool

Date: 2026-08-25

Status: implemented mechanism, nonzero-range discovery, node integration, and
production owner registration

## Decision

Registry slot selection uses a compact authoritative atomic bitmap rather than
a pointer freelist, counter, or tree. One pool owns an immutable contiguous
range of global registry slots:

```text
global slot = first_slot + local bit index
```

The production ceiling is 4,095 slots. Sixty-four atomic 64-bit words occupy
512 bytes; a separate 64-byte line stores immutable range geometry and padding.
The complete pool is 576 bytes and 64-byte aligned. It contains no pointer and
never resides in payload.

The bitmap is intentionally flat. Registration and final thread-domain close
are cold operations, so a summary word would add another shared publication
write to every release. A caller-provided local hint spreads acquisition across
the eight leaf cache lines.

## Acquisition and return

Acquisition scans from the hint to the range end and then wraps once. For each
candidate word it performs one acquire CAS clearing its lowest eligible bit. A
failed CAS means another operation progressed; the caller proceeds to the next
word instead of retrying or polling that line. Consequently one call may report
a transient `UNAVAILABLE` during interference even if another bit still exists.
Registration policy may try again later or use another node.

The scan visits at most 65 word ranges: the word containing a non-word-aligned
hint can occur once for its suffix and once for its prefix. It performs at most
one CAS per visit. An actually empty ceiling pool costs 64 relaxed loads and no
RMW.

Return performs one release `fetch_or` after the registry record has completed
`CLOSING -> AVAILABLE`. A later successful acquire CAS observes that close.
The old leaf value rejects duplicate return. The slot is not returned after
corruption, generation exhaustion, or an uncertain close; keeping its bit clear
quarantines that exact registry lifetime from reuse.

All leaf lines are explicitly shared cold metadata. Packing eight words per
cache line accepts possible registration-time contention in exchange for the
576-byte fixed footprint. No local allocation, local free, small remote free,
page allocation, or payload operation accesses the pool.

## Node-range discovery prerequisite

The abandoned-domain mechanism now has range-aware publication and adoption
entry points. A node-local bit is an index relative to `first_slot`, while the
registry record and token retain the global slot:

```text
local = token.slot - first_slot
record = first_record + local
signal = abandoned_bits[local]
```

The original zero-based entry points remain small compatibility wrappers.
Bounds prove the complete `[first_slot, first_slot + count)` range fits the
4,095-slot registry before any subtraction or record access.

This is the missing representation prerequisite for NUMA-capable node
bootstrap. The bootstrap can assign disjoint contiguous global slot ranges,
prepare every guarded registry page intersecting a range, and then permit the
existing direct fallback scan over only those known-accessible records. The
guarded reservation/commit transaction is implemented in
[node-pool.md](node-pool.md).

## Footprint and measurements

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| acquire + release, 1 thread | 9.56 ns | 9.67 ns |
| acquire + release, 2 threads | 59.3 ns | 62.2 ns |
| acquire + release, 4 threads | 36.7 ns | 36.0 ns |
| acquire + release, 8 threads | 23.6 ns | 24.4 ns |
| empty 4,095-slot scan | 47.6 ns | 36.9 ns |

Threaded rows report CPU time per operation. Each thread starts 509 slots apart,
so they exercise separate leaves rather than deliberately hammering one bit.
They are registry-lifecycle costs, not allocation throughput. The two-thread
result is visibly noisy/platform-sensitive and remains a regression signal,
not a scaling claim.

The slot-pool object has 900/1,044 executable-section bytes and 1,124/1,292
bytes in the `size` text column for GCC/Clang. The complete archive is
50,060/55,883 text bytes, a 1,280/1,412-byte increase over the guarded-registry
checkpoint including range-aware abandoned-set wrappers. AArch64 inspection
shows bounded word loops and one acquire CAS per candidate word; return lowers
to one release atomic set. There is no lock, unbounded retry, VM call,
allocation, payload access, or sequentially consistent operation.

Five focused slot-pool tests cover fixed layout/lock-free atomics, nonzero range
and wrap, exhaustive production-ceiling uniqueness/exhaustion, concurrent
claim/release exclusion, invalid dimensions, duplicate returns, corruption,
and output stability. An abandoned-set test proves a nonzero global range and
rejects an outside token.
The complete 248-test development, ASan+UBSan, and TSan suites pass, along with
dependency-aware clang-tidy, clang-format, the dependency-free Release build,
and MinGW Windows x64 cross-compilation.

Raw commands, variability, sizes, and assembly notes are in
[`benchmark-results/2026-08-25-registry-slot-pool-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-registry-slot-pool-wsl2-aarch64.txt).

## Next boundary

The guarded production node bootstrap in [node-pool.md](node-pool.md) and
[owner-domain registration](owner-domain.md) now acquire, activate, close, and
return these slots through production storage. The next boundary is the Phase
3 single-thread slab path.
