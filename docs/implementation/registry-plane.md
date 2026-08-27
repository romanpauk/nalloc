# Guarded owner-registry plane

Date: 2026-08-25

Status: implemented lazy commitment, arithmetic resolution, and guarded node
range integration

## Decision

The 64-byte explicitly shared owner-registry records occupy a separate guarded
virtual region indexed directly by their 12-bit slot. They do not share pages
with immutable manifests or owner-local state. Registration, abandonment, and
adoption intentionally modify these cache-line-isolated records, while the
manifest becomes read-only during abandonment and owner-local state has one
writer. Allocation-unit remote frees do not access the registry plane.

```text
commit root (eager)
  -> primary commit-state page (lazy)
       -> registry page (lazy)
            -> 64-byte registry record for owner slot
```

The 4,095-slot ceiling contains 262,080 record bytes and rounds to a 256-KiB
plane. At 4-KiB native pages this is 64 target pages and 512 bytes of additional
primary commit records. The records fit existing page-rounding slack: G16
commit state remains 68,228 KiB and its eager root remains 136 KiB. A completely
fresh registry path commits at most one state page and one target page, or 8
KiB. It never commits or accesses payload.

## Mapping and publication

Checked arithmetic derives both the record and its commit hierarchy:

```text
record       = registry_base + slot * 64
target_page  = align_down(record, native_page)
state_index  = lifecycle_pages + chunk_pages + descriptor_pages
               + manifest_pages + target_page_index
state_record = commit_state_base + state_index * 8
state_page   = align_down(state_record, native_page)
root_record  = commit_root_base + state_page_index * 8
```

The slot ceiling, complete record extent, multiply/add overflow, bases, and
parent extents are checked before integer-to-pointer conversion. There is no
table, tree, hash, stored address, payload header, or intrusive link.

`nalloc_registry_plane_prepare` applies the shared skip-don't-wait metadata
transaction. The winner commits and atomically initializes every registry
record in one native page before release publication. A contender that observes
an in-progress state or target commit returns `SKIPPED`; it neither polls nor
performs duplicate VM work. Failed or uncertain VM work quarantines only the
exact state or target commit unit. The output address is unchanged unless the
complete path is `READY`.

`nalloc_registry_plane_resolve` performs non-mutating slot routing after
acquire-observing root and target readiness. The token companion first validates
and decodes the compact token, then routes by slot. It intentionally does not
accept a stale generation as current: all owner-registry state operations still
compare the exact token generation in the resolved record.

Preparation is cold registration/bootstrap work. Resolution makes no VM call.
Local malloc/free, slab remote free, and owner-local page allocation do not use
this plane. Medium remote return reaches one isolated registry line only after
the later runtime has already resolved the stable owner token.

## Integration boundary

This slice is a reusable guarded-plane mechanism, not a node policy. The
fixture-backed abandoned-set scan currently accepts a contiguous accessible
record array. Pointing it at the virtual maximum plane would be unsafe because
unprepared pages remain inaccessible. The production node pool therefore
accepts an immutable assigned slot range, initializes its slot-pool mechanism,
and prepares every registry page covering that range before publication. This
selects the first of the two considered discovery contracts:

- an accessible committed-prefix invariant for bounded direct scans; or
- a resolver-aware discovery scan that never dereferences an unready page.

The [node-pool transaction](node-pool.md) places registry preparation,
abandoned discovery, and claim roots behind one lifetime while leaving NUMA
identity and placement as policy. The accessible-range invariant is explicit
at that boundary rather than hidden inside the generic registry mechanism.

The lock-free range allocation and nonzero-range discovery prerequisite is now
implemented in [registry-slot-pool.md](registry-slot-pool.md). The guarded node
bootstrap now prepares every page in its assigned range before publishing
direct scanning; see [node-pool.md](node-pool.md).

## Footprint and measurements

At G16/4 KiB:

| Quantity | Cost |
|---|---:|
| registry records | 4,095 / 262,080 bytes |
| registry reservation | 256 KiB virtual |
| new primary commit-state records | 64 / 512 bytes virtual |
| primary commit-state rounded increase | 0 bytes |
| eager root increase | 0 bytes |
| first completely fresh path | at most 8 KiB committed |
| payload metadata | 0 bytes |

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| checked first registry location | 1.50 ns | 1.07 ns |
| checked last registry location | 1.50 ns | 1.07 ns |
| resolve ready registry record | 6.87 ns | 6.52 ns |
| reject unready registry record | 6.70 ns | 6.54 ns |
| resolve valid compact token | 7.81 ns | 8.15 ns |

The plane object has 412/456 executable-section bytes and 572/688 bytes in the
`size` text column. The complete archive is 48,780/54,471 text bytes, an
828/921-byte increase over the manifest checkpoint including geometry changes.
GCC and Clang AArch64 resolution call checked arithmetic and the shared
two-level readiness helper. They contain no lock, retry loop, VM call,
allocation, payload access, or sequentially consistent operation.

Four focused GoogleTests cover two-level first use and target-page
amortization, exact token routing, failure at both VM levels, a stalled first-
touch owner with an immediate competing `SKIPPED`, and invalid/output-stability
boundaries. Exact G16/4-KiB and G1/64-KiB sizes and first/last arithmetic
mappings are frozen in the geometry suite.
The complete 242-test development, ASan+UBSan, and TSan suites pass, along with
dependency-aware clang-tidy, clang-format, the dependency-free Release build,
and MinGW Windows x64 cross-compilation.

Raw commands, variability, sizes, and assembly notes are in
[`benchmark-results/2026-08-25-registry-plane-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-registry-plane-wsl2-aarch64.txt).

## Next boundary

Production node integration is complete in [node-pool.md](node-pool.md). The
owner-domain registration against a resolved node is now implemented in
[owner-domain.md](owner-domain.md), while NUMA
placement remains outside these geometry and lifecycle mechanisms.
