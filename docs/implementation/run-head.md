# Historical external medium-run head

Date: 2026-08-24

Status: historical exact-run checkpoint. Its source, tests, benchmarks, and
production callers were removed after medium converged on `unit_slab`,
2026-08-26. The text and raw results below are retained only as design evidence.

## Boundary

This package provides the independently testable 32-byte external record for a
medium allocation. The record is addressed by its head page ID and never lives
in, points into, or accesses payload. This slice does not commit the 128-GiB G16
run shadow, publish an owner-registry queue by itself, commit payload, or change
the owner-local page arena. The separate owner-registry mechanism now performs
that publication.

One transaction activates an already initialized record only after page and
descriptor reservation. It claims the record, writes every immutable field,
and release-publishes `LIVE`. Exactly one legitimate free can claim that
lifetime. A remote winner writes an external compact-ID link and publishes
`RETURNED` before a later registry operation publishes the head page ID.

## Representation and cost

```text
bytes  0..7   atomic state/generation/owner word
bytes  8..11  next returned run-head page ID
bytes 12..15  usable size
bytes 16..17  exact page count
bytes 18..19  returned user-pointer offset from head page
bytes 20..21  NUMA node ID
byte      22  log2 alignment
byte      23  live-shape commit/zero flags
bytes 24..31  reserved, zero in a live canonical record
```

The state word reuses the proven compact ownership shape:

```text
[ 2: 0] state
[31: 3] nonwrapping generation
[63:32] owner token
```

The record is exactly 32 bytes and eight-byte aligned. At the G16 ceiling, the
existing direct run-head shadow reserves 128 GiB, but this slice adds no virtual
reservation, commit-state record, or eager resident byte. Only head records
will be activated. Guarded commitment must be measured separately because
page-granular commitment for this large sparse plane would materially increase
the commit-state and root footprints.

Two adjacent records share a cache line. The measured two-writer cost is severe,
so activation requires at least two payload pages. Nonoverlapping live run
heads are therefore at least 64 record bytes apart and cannot share a cache
line. One-page allocations remain in the slab regime, including on systems
with 64-KiB pages. This deliberate constraint avoids universal 64-byte records,
which would add another 128 GiB of G16 virtual shadow.

## Lifecycle and ownership

```text
UNINITIALIZED -> INITIALIZING -> LIVE -> RETIRING -> AVAILABLE
                                  |
                                  +-> INITIALIZING -> LIVE  (owner resize)
                                  |
                                  v
                              RETURNING -> RETURNED -> RETIRING

INITIALIZING / RETURNING / RETURNED / RETIRING -> QUARANTINED
```

Activation accepts only `UNINITIALIZED` or `AVAILABLE`, advances a 29-bit
generation without wrapping, and uses two CAS operations around ordinary field
writes. The owner uses `LIVE -> RETIRING` for local return. A remote free uses
`LIVE -> RETURNING`, writes the external next ID, and release-publishes
`RETURNED`; the owner registry then publishes this record ID. After an acquire
queue drain, the owner or adopter uses `RETURNED -> RETIRING`.

Descriptor clearing, owner-local bitmap return, and payload retention/discard
occur while `RETIRING`. Only afterward does `finish_retire` release-publish
`AVAILABLE`. A stale owner-generation stamp cannot mutate a reused record.
Generation exhaustion quarantines rather than wraps. Unexpected uncertainty in
an exclusively claimed transition can likewise quarantine the exact stamp.

The stable owner also reuses `INITIALIZING` as the private state for in-place
shape replacement. It acquire-release claims `LIVE`, changes only owner-local
bitmap/descriptor state and private head fields, then release-publishes `LIVE`
with the same owner-generation stamp. A known-safe failure release-aborts to
the unchanged shape. A remote return performs one failed CAS while the state is
transient and never waits. This adds no state value or record byte. Allocation
lifetime synchronization remains a caller requirement for `realloc` versus
free on the same object.

All standalone run-head operations are bounded and allocation-free. There is no
lock, retry loop, VM call, payload access, tree, hash, stored address, or
sequentially consistent operation. This state machine is lock-free on the
measured AArch64 platform. The MPSC publication is now implemented with a
lock-free CAS retry without changing this record contract; see
[owner-registry.md](owner-registry.md).

## Memory order

- Activation claims with acquire-release, writes all fields privately, then
  release-publishes `LIVE`.
- Resize claims `LIVE -> INITIALIZING` with acquire-release, consuming the old
  publication and excluding a return winner. Finish or abort release-publishes
  `LIVE`; finish writes the replacement fields before that publication.
- The return winner uses acquire-release `LIVE -> RETURNING`, consuming the
  immutable field publication while establishing exclusive return authority.
- Link completion release-publishes `RETURNED`. Registry-head publication must
  occur later with release ordering; owner drain must acquire that head before
  reading the link.
- Local or returned retirement begins with acquire-release. Completion and
  quarantine use release CAS.
- Snapshots and guarded field/link reads use acquire loads.

There is necessarily a bounded in-flight interval between `RETURNED` and
registry-head publication. A registry publication lease pins final token reuse
until every publisher that entered against the stable owner token has either
published or quarantined its run. Abandonment/adoption proceeds without waiting
for that interval; close fails immediately while it remains. See
[owner-registry.md](owner-registry.md).

## Verification and measured cost

Focused GoogleTests cover exact layout/alignment, native-page array
initialization, and runtime lock freedom; field publication; local and returned
lifetimes; external link visibility; sixteen-way one-winner return contention;
release/acquire field visibility;
resize finish/abort and return exclusion; 50,000 deterministic mixed lifetimes;
generation exhaustion; quarantine;
invalid dimensions, stale stamps, corruption, and output stability. The TSan
focused suite passes. The complete 182-test development, ASan+UBSan, and TSan
suites pass, along with dependency-aware clang-tidy, clang-format, the
dependency-free build, and MinGW Windows x64 cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| activate + local retire | 16.4 ns | 18.8 ns |
| activate + remote states + retire | 25.2 ns | 27.3 ns |
| acquire lifecycle snapshot | 1.71 ns | 2.22 ns |
| adjacent records, 2 threads | 97.6 ns | 106 ns |
| cache-line-spaced records, 2 threads | 16.5 ns | 19.0 ns |
| cache-line-spaced records, 8 threads | 19.3 ns | 21.9 ns |

The local lifetime contains four lifecycle CAS operations. The remote lifetime
contains five and writes an external next ID; it deliberately excludes the
separately measured registry-head CAS. These are record-mechanism costs, not
medium allocation latency or allocator throughput.

The adjacent-record benchmark deliberately assigns impossible overlapping head
IDs to otherwise valid records. The roughly sixfold two-thread penalty is the
evidence for keeping dense 32-byte storage while excluding one-page medium
runs. Cache-line-spaced records remain close to one thread through eight
workers.

The production object has 1,612/2,140 bytes of executable sections with
GCC/Clang. The complete archive is 36,816/40,180 text bytes, a 2,196/2,780-byte
increase over the descriptor-publication checkpoint when unwind tables are
included. AArch64 inspection shows `begin_return` is a small tail call into the
shared bounded CAS helper; it contains no loop, VM, payload access, or stronger
than acquire-release ordering.

Raw commands, environment, coefficients of variation, sizes, and assembly
notes are in
[`benchmark-results/2026-08-24-run-head-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-run-head-wsl2-aarch64.txt).

## Next boundary

The complete descriptor/run/page retirement transaction is implemented in
[returned-run.md](returned-run.md), and the production guarded storage and
arithmetic resolver are implemented in [run-plane.md](run-plane.md). Guarded
manifest placement is the next recovery bootstrap boundary.
