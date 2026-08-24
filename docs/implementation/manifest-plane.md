# Guarded owned-chunk manifest plane

Date: 2026-08-25

Status: implemented lazy commitment and production recovery integration

## Decision

The 64-byte immutable owned-chunk manifests now occupy a separate guarded
virtual region indexed directly by the 12-bit owner-registry slot. The plane is
governed by the existing two-level primary metadata hierarchy:

```text
commit root (eager)
  -> primary commit-state page (lazy)
       -> manifest page (lazy)
            -> 64-byte manifest for owner slot
```

The slot ceiling is 4,095, so the target plane contains 262,080 record bytes
and rounds to 256 KiB. With 4-KiB native pages it has 64 target pages and adds
64 eight-byte records, or 512 bytes, to the primary commit-state domain. That
extension rounds the G16 commit-state reservation from 68,224 KiB to 68,228
KiB but does not enlarge the already rounded 136-KiB eager root. One completely
fresh manifest path commits at most one 4-KiB state page and one 4-KiB target
page. No payload page is committed or touched.

## Mapping and publication

Checked arithmetic derives the record and its existing primary commit
location:

```text
record       = manifest_base + slot * 64
target_page  = align_down(record, native_page)
state_index  = lifecycle_pages + chunk_pages + descriptor_pages
               + target_page_index
state_record = commit_state_base + state_index * 8
state_page   = align_down(state_record, native_page)
root_record  = commit_root_base + state_page_index * 8
```

The slot ceiling, record extent, multiply/add overflow, bases, and parent
extents are checked before integer-to-pointer conversion. There is no table,
tree, hash, stored address, payload header, or per-record pointer.

`nalloc_manifest_plane_prepare` uses the shared skip-don't-wait metadata
transaction. The winning caller commits and zero-initializes every manifest in
one native page, then release-publishes it. A contender observing `COMMITTING`
or `ROLLING_BACK` returns `SKIPPED` immediately. Failed or uncertain VM work
quarantines only the exact state or target unit. Output remains unchanged
unless the complete path is `READY`.

`nalloc_manifest_plane_resolve` is non-mutating. It derives the record and
acquire-checks root then target commit state before returning the address.
Stable-domain recovery no longer accepts an injected manifest array:
abandonment prepares the selected slot before writing the immutable manifest,
and adoption resolves it from geometry after winning the registry transition.
Registry `ABANDONED` still release-publishes ordinary manifest writes to the
acquire adopter. Commit-state publication independently proves that the target
page is accessible.

Manifest preparation is cold thread-lifecycle work and may perform two VM
commits only on first use of a native manifest page. Resolution performs no VM
call. Local allocation, local free, remote bitmap return, and medium-run return
are unchanged and never access this plane.

## Footprint and measurements

At G16/4 KiB:

| Quantity | Cost |
|---|---:|
| manifest records | 4,095 / 262,080 bytes |
| manifest reservation | 256 KiB virtual |
| new primary commit-state records | 64 / 512 bytes virtual |
| primary commit-state rounded increase | 4 KiB virtual |
| eager root increase | 0 bytes |
| first completely fresh path | at most 8 KiB committed |
| payload metadata | 0 bytes |

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| checked first manifest location | 1.60 ns | 1.09 ns |
| checked last manifest location | 1.59 ns | 1.11 ns |
| resolve ready manifest | 6.97 ns | 7.31 ns |
| reject unready manifest | 7.22 ns | 6.94 ns |
| stable handoff, no descriptors | 193 ns | 164 ns |
| stable handoff, one descriptor | 1,746 ns | 1,710 ns |

Relative to the guarded-run checkpoint, production manifest resolution adds
31/25 ns to the undescribed GCC/Clang handoff and 32/18 ns to the described
case. The plane object has 320/356 executable-section bytes and 448/540 bytes
in the `size` text column. The complete archive is 47,952/53,550 text bytes, a
740/841-byte increase including geometry and recovery integration. GCC and
Clang AArch64 resolution each call checked arithmetic and the shared two-level
readiness helper; they contain no lock, retry loop, VM call, allocation,
payload access, or sequentially consistent operation.

Four focused GoogleTests cover two-level first use and target-page
amortization, failure at both VM levels, a stalled first-touch owner with
immediate competing `SKIPPED`, and invalid/output-stability boundaries. Exact
G16/4-KiB and G1/64-KiB reservation sizes and first/last mappings are frozen in
the geometry suite. Nine stable-domain tests exercise the real guarded plane.
The complete 238-test development, ASan+UBSan, and TSan suites pass, along with
dependency-aware clang-tidy, clang-format, the dependency-free Release build,
and MinGW Windows x64 cross-compilation.

Raw commands, variability, sizes, and assembly notes are in
[`benchmark-results/2026-08-25-manifest-plane-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-manifest-plane-wsl2-aarch64.txt).

## Next boundary

The guarded owner-registry plane is complete in
[registry-plane.md](registry-plane.md). The production
[node pool](node-pool.md) now places it and node-local discovery/claim roots
behind one guarded lifetime. [Owner-domain registration](owner-domain.md) now
gives Phase 3 thread state a stable token without test fixtures. The manifest
plane itself is policy-neutral and complete.
