# Historical guarded sparse run-record plane

Date: 2026-08-25

Status: historical exact-run checkpoint. The generic geometry region remains
reserved under its original `RUN` name for current unit-slab heads, but the
run-plane source, tests, and benchmarks were removed on 2026-08-26.

## Decision

The 32-byte external run-head plane retains direct page-ID indexing and native-
metadata-page commitment. A new guarded run commit-state region supplies one
eight-byte state record per native run-record page. Its own native pages are
governed by records appended to the existing lazy commit-state plane, whose
pages remain governed by the existing eagerly committed root:

```text
existing commit root (eager)
  -> appended run-root record page in existing commit-state plane (lazy)
       -> run commit-state page (lazy)
            -> 32-byte run-record page (lazy)
```

At G16/4 KiB, the 128-GiB virtual run plane contains 33,554,432 native pages.
Its state plane is therefore 256 MiB. The 65,536 state pages require 512 KiB of
appended run-root records in the existing commit-state plane. Those additional
128 pages required only 1,024 more bytes of top records; at this checkpoint the
root still rounded to 136 KiB, so run support committed no additional root
page. The later slab plane raises the current root to 140 KiB. All sizes are
virtual reservations except the root.

One newly selected run path commits at most three 4-KiB metadata pages: its
run-root page, run-state page, and run-record page. Nearby heads amortize the
upper levels, and 128 possible page IDs share one committed run-record page.
No payload page is committed or touched.

## Alternatives evaluated

Direct two-level native-page commitment would keep the 256-MiB virtual state
plane but eagerly commit an additional 512-KiB root at G16. It saves one first-
touch metadata page and one readiness observation, but charges every allocator
instance for sparse capacity it may never use.

Coarser target units reduce virtual state but increase sparse RSS:

| Run target unit | G16 state reservation | First target commitment |
|---:|---:|---:|
| 4 KiB, direct two-level | 256 MiB | 4 KiB |
| 4 KiB, selected three-level | 256 MiB | 4 KiB |
| 16 KiB | 64 MiB | 16 KiB |
| 64 KiB | 16 MiB | 64 KiB |

Virtual state does not consume physical pages until selected, while the larger
target units immediately fault and initialize metadata for many unused page
IDs. The selected hierarchy therefore favors sparse resident working set over
one less cold lookup. It reuses the existing commit lifecycle and appends its
middle-level records rather than adding a separate run-root reservation.

## Mapping and lifecycle

Checked arithmetic derives all seven transient addresses from the page ID and
layout bases:

```text
record       = run_base + page_id * 32
target_page  = align_down(record, native_page)
state_record = run_state_base + target_page_index * 8
state_page   = align_down(state_record, native_page)
root_record  = commit_state_base +
               (primary_target_pages + state_page_index) * 8
root_page    = align_down(root_record, native_page)
top_record   = commit_root_base + root_page_index * 8
```

Bounds, multiply/add overflow, the invalid compact-ID sentinel, and final
record extents are checked before any integer-to-pointer conversion. There is
no table, hash, tree, stored address, or payload header.

`nalloc_run_plane_prepare` executes the existing skip-don't-wait VM transaction
at each level. Each winner commits and fully initializes one private page, then
release-publishes `COMMITTED`. Another thread observing `COMMITTING` or
`ROLLING_BACK` returns `SKIPPED` immediately; it never polls. A failed or
uncertain commit quarantines only that exact metadata unit. Output remains
unchanged unless all three levels report `READY`.

The adapter now accepts only page IDs below the layout's ordinary-chunk
boundary. The [large-plane adapter](large-metadata.md) uses the same geometry
and hierarchy above that chunk-aligned boundary but initializes complete target
pages as `nalloc_large_head_record`. The two adapters therefore cannot create
conflicting C object types in one native metadata page.

`nalloc_run_plane_resolve` is non-mutating. It acquire-checks top, root, and
state records in order and forms no child pointer until its parent publication
proves the page accessible. Only then does it return the exact external run-
head record. Stable-domain recovery now constructs this production resolver
internally; callers can no longer substitute an unguarded source. The generic
returned-run reclaimer retains injection for isolated mechanism tests.

Preparation is medium-allocation cold work and may perform up to three VM
commits. Resolution is medium cleanup/recovery work. Local small allocation,
same-owner small free, and the one-atomic small remote-free path are unchanged.

## Footprint and measurements

At G16/4 KiB:

| Quantity | Cost |
|---|---:|
| Existing run-record reservation | 128 GiB virtual |
| New run commit-state reservation | 256 MiB virtual |
| Existing commit-state extension | 512 KiB virtual |
| Eager root increase | 0 bytes after rounding |
| First completely fresh path | at most 12 KiB committed |
| Persistent payload metadata | 0 bytes |

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| checked first run location | 4.35 ns | 4.90 ns |
| checked last run location | 4.47 ns | 5.07 ns |
| resolve ready record | 8.60 ns | 8.18 ns |
| reject unready record | 8.60 ns | 8.19 ns |
| reconcile one run, production resolver | 359 ns | 354 ns |
| reconcile 64 runs, production resolver | 5,442 ns | 5,534 ns |
| amortized 64-run reconciliation | 85.0 ns/run | 86.5 ns/run |

The resolver adds about 15.1/18.8 ns per reclaimed run relative to the direct
fixture checkpoint, including two complete checked resolutions. Empty stable-
domain recovery remains 162/139 ns and the described case 1,714/1,692 ns.

The run-plane object has 448/516 bytes of executable sections and 624/676 bytes
in the `size` text column with GCC/Clang. The complete core archive is
47,212/52,709 text bytes, a 1,368/1,529-byte increase over the returned-run
checkpoint including geometry and recovery integration. The resolver assembly
contains checked arithmetic and three acquire snapshot calls/expansions; it has
no lock, retry loop, VM call, allocation, payload access, or sequentially
consistent operation.

Four focused GoogleTests cover three-level first use and upper-level
amortization, failure at each VM level, a stalled first-touch owner with
immediate competing `SKIPPED`, and invalid/output-stability boundaries. Exact
G16/4-KiB and G1/64-KiB first/last mappings and sizes are frozen in the geometry
suite. Recovery integration exercises the real guarded plane. The complete 234-
test development, ASan+UBSan, and TSan suites pass, along with dependency-aware
clang-tidy, clang-format, the dependency-free build, and MinGW Windows x64
cross-compilation.

Raw commands, variability, bootstrap recheck, footprint, and assembly notes are
in
[`benchmark-results/2026-08-25-run-plane-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-run-plane-wsl2-aarch64.txt).

## Next boundary

The compact owned-chunk manifests now use the guarded arithmetic plane recorded
in [manifest-plane.md](manifest-plane.md), so stable-domain recovery no longer
depends on test-fixture manifest storage. Guarded registry placement is
implemented in [registry-plane.md](registry-plane.md), and guarded top-level
node ownership is implemented in [node-pool.md](node-pool.md).
