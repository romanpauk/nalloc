# Phase 5 fixed extent partition

Date: 2026-08-25

Status: immutable 4-KiB profile partition, checked chunk routing, ordinary
node-pool exclusion, guarded group materialization, and page-slot mechanism
composition implemented

## Contract

This checkpoint gives every 4-KiB geometry chunk exactly one static role:
ordinary pool, extent-class extent, or alignment padding. The generated mapping is
immutable and allocator-agnostic. It performs no allocation, OS call, lock,
atomic operation, payload access, or mutable cache-line write. A checked cold
boundary validates profile/chunk IDs; routing inside the reserved tail uses a
bounded binary search over 25 spans.

The geometry layout publishes `ordinary_chunk_count` with the configured
geometry. Node-pool bootstrap rejects any complete 256-chunk claim group whose
half-open range crosses that boundary. The extent pool separately materializes
its extent-class groups from generated configs. Thus ordinary and extent
claim mechanisms can never publish ownership of the same chunk.

For the 4-KiB profiles, bootstrap aligns the payload window to 1 GiB, the
largest generated stride and supported extent alignment. Every extent class start is a
multiple of its stride and the existing mapper accepts an alignment only when
that stride is divisible by it. Together these facts make the eventual payload
address meet the requested power-of-two alignment. The leading alignment guard
is reserved/inaccessible virtual space and is never committed merely because of
the stronger base alignment.

No mutable state is added. The generated read-only footprint is:

| Records | Count | Bytes each | Total |
|---|---:|---:|---:|
| profile partition | 3 | 8 | 24 |
| extent class span | 3 x 25 | 8 | 600 |
| total | | | 624 |

The geometry layout's new 32-bit boundary consumes existing 64-bit tail padding,
so its 544-byte footprint does not grow. A checked group config is eight bytes
and contains only compact IDs/counts.

## Generated division

Each profile reserves its final one-eighth for the same 25 extent classes. The
ordinary prefix remains divisible by the 256-chunk claim-group capacity:

| Profile | Total chunks | Ordinary chunks | Reserved chunks |
|---|---:|---:|---:|
| G16 | 8,388,608 | 7,340,032 | 1,048,576 |
| G4 | 2,097,152 | 1,835,008 | 262,144 |
| G1 | 524,288 | 458,752 | 65,536 |

At 2 MiB per chunk these tails reserve 2 TiB, 512 GiB, and 128 GiB of virtual
space respectively. The policy deliberately spends virtual space, not committed
or resident memory.

Every extent class receives an equal chunk budget before rounding. Its start is aligned
up to its generated stride and its extent count is the whole number of strides
that fits that budget. This favors many small extents without starving the
1-GiB class. It is a neutral initial distribution, not a measured production
optimum. Across a complete profile, inter-extent class alignment consumes at most 822
chunks; G16 and G4 each leave a final 512-chunk tail and G1 ends exactly at its
window boundary.

One extent class composes as many 256-extent atomic groups as needed. The largest case
is 164 groups, so a strong 16-bit group ID is sufficient. A route identifies
extent class, group, group-local extent, and chunk offset in eight bytes. Free-time
classification therefore requires no hash table, tree, payload header, or
stored pointer.

## Page-size boundary

The generated extent classes currently describe 4-KiB pages and 2-MiB
chunks. A geometry bootstrapped with another native page size keeps
`ordinary_chunk_count == geometry.chunk_count`; it does not silently apply the
4-KiB division to different chunk sizes. Supporting 16-KiB/64-KiB native pages
requires generated page-size-specific candidates or a normalized byte-geometry
decision with its own virtual-fragmentation evidence.

## Correctness and next lifecycle

GoogleTests validate all profile/extent class boundaries, every group config, compact
layout sizes, corrupt candidates, invalid IDs, and 150,000 deterministic random
chunks against an independent linear classifier. Bootstrap tests cover both the
4-KiB partition and the non-4-KiB fallback. Node-pool tests prove rejection at
the ordinary boundary before any VM call.

Seven-repetition Release medians on WSL2 AArch64 are 1.94 ns with GCC and 1.50
ns with Clang for the checked ordinary-prefix predicate. Cycling through the
reserved tail, including padding, costs 4.90--5.00 ns with GCC and 5.43--5.82
ns with Clang across G1/G4/G16. The complete mechanism object, including its
624-byte tables, occupies 2,076 bytes of GCC and 2,108 bytes of Clang `.text`
column. These are cold geometry/free-routing costs, not allocation lifecycle
latency. Commands, environment, assembly scope, and complete results are in
[`benchmark-results/2026-08-25-extent-partition-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-extent-partition-wsl2-aarch64.txt).
The complete development and ASan+UBSan suites, dependency-aware clang-tidy,
clang-format, dependency-free Release build, and MinGW Windows x64 cross-build
also pass.

The separately mapped [extent pool](extent-pool.md) materializes all generated
groups behind an immutable page-separated directory. The external head and
[page-slot mechanism](page-slot.md) now perform this transaction:

1. claim one complete extent;
2. prepare all external metadata pages;
3. commit only the requested payload-page range;
4. publish page descriptors last;
5. return the pointer;
6. on free, retire descriptors/head before release-publishing the extent bit.

Fallible metadata/payload VM steps have fake-backend failure injection and
exact quarantine ownership. The partition itself remains mechanism; cutover,
extent class-selection cursor, physical reclamation, and adaptive huge-page policy
remain replaceable policy.
