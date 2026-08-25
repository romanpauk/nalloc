# Guarded production node pool

Date: 2026-08-25

Status: implemented guarded bootstrap, registry-range publication, and cleanup;
consumed by production owner registration

## Decision and layout

`nalloc_node_pool` is the production lifetime boundary for one allocator node.
NUMA selection and range assignment remain caller policy; the VM backend
context can later carry node-specific reserve/commit hooks. One guarded
reservation owns these contiguous out-of-band metadata components:

| Offset | Component | Bytes |
|---:|---|---:|
| 0 | advisory chunk-claim directory | 4,224 |
| 4,224 | abandoned-domain set | 512 |
| 4,736 | registry slot pool | 576 |
| 5,312 | contiguous chunk-claim groups | `group_count * 64` |

Every component and claim group begins on a 64-byte boundary. The committed
interior is rounded to a native page. Its leading guard is one allocation
granularity and its trailing guard is one native page; both remain inaccessible
under the VM reservation contract.

The separately stored node handle is one 64-byte cache line. It contains only
the reservation, checked sizes, immutable compact range geometry, and an
ordinary externally published state. It stores no component pointer. A
resolved view reconstructs all node component addresses arithmetically and the
first registry record through the fixed global geometry. The handle is cold
global metadata and never resides in payload.

At the G16 ceiling, 32,768 groups contribute exactly 2 MiB. With the 5,312-byte
control prefix and 4-KiB pages, the node commits 2,105,344 bytes and reserves
2,113,536 bytes including guards. One G1-wide 2,048-group node commits 139,264
bytes. The per-node slot and abandoned planes remain fixed even when a node
receives a smaller slot range.

## Bootstrap and publication

Bootstrap is one cold, single-owner transaction:

1. validate the geometry, group range, slot range, VM page size, and every size
   calculation;
2. reserve one inaccessible region with leading and trailing guards;
3. commit only the page-rounded interior;
4. initialize the claim directory, abandoned set, slot pool, and every
   contiguous claim group;
5. use the first prospective registry token as the metadata-commit transaction
   owner and prepare one representative slot in every registry page
   intersecting the assigned range;
6. publish the ordinary `READY` handle to its caller.

The caller must establish a release/acquire edge when publishing the completed
handle or a pointer to it to other threads. No internal atomic state is added
for a publication operation that occurs once under a higher-level node-table
lifetime.

Only step 5 can encounter another allocator thread. Existing metadata
commit-state remains authoritative. `COMMITTING` or `ROLLING_BACK` returns
`RETRYABLE` immediately; bootstrap never polls the other owner. A failed or
uncertain registry commit reports `QUARANTINED` and never publishes the node.
At 4-KiB pages the full 4,095-slot range needs at most 64 target-page
preparations.

After `READY`, the node view safely supports direct abandoned scans because
every record page intersecting `[first_slot, first_slot + slot_count)` is known
accessible. Slot tokens remain global while records, abandoned bits, and claim
groups are exposed as contiguous node-local arrays.

## Failure and release

Failure before publication releases the private node reservation. Registry
pages already made `COMMITTED` remain initialized in the global guarded plane:
they may share a native page with another assigned range, and retaining ready
metadata is both safe and cheaper than a cross-node decommit protocol.

If reservation release fails, the caller receives a `CLEANUP_REQUIRED` result
and the exact reservation remains in a cleanup-only handle. Normal resolution
rejects that handle. `nalloc_node_pool_release` can retry the OS release.
Ordinary node release requires external quiescence and makes the handle
cleanup-only before calling the OS, so a failed release cannot accidentally
resume allocator use.

VM reserve, commit, and release may block inside the OS and sit outside the
allocator lock-free guarantee. Apart from those calls, the bootstrap uses
bounded initialization and the existing skip-don't-wait metadata lifecycle.
It introduces no mutex, spinlock, payload access, allocation through the public
API, or sequentially consistent atomic.

## Verification and measured cost

Eight focused GoogleTests cover component offsets and guards, complete
registry-range preparation, real slot/directory operations, metadata-only
abandoned discovery, reserve plus every commit failure, cleanup-release
failure, a bootstrap owner paused in one shared registry page, invalid and
ceiling dimensions, corruption/output stability, and a real platform
bootstrap/release smoke test. The complete 256-test development, ASan+UBSan,
and TSan suites pass, along with dependency-aware clang-tidy, clang-format, the
dependency-free Release build, and MinGW Windows x64 cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| resolve checked components, 1 group | 6.98 ns | 7.36 ns |
| resolve checked components, 2,048 groups | 6.95 ns | 7.40 ns |
| bootstrap + release, ready registry, 1 group | 6.09 us | 6.15 us |
| bootstrap + release, ready registry, 2,048 groups | 26.25 us | 25.30 us |

The bootstrap rows include real platform reserve, commit, deterministic
initialization, and release. Fixture setup prepares the registry page first, so
they intentionally exclude first-use global registry commitment. They are cold
node-lifecycle costs, not allocator throughput.

The node-pool object has 2,644/2,676 executable-section bytes and 2,956/3,292
bytes in the `size` text column for GCC/Clang. The complete archive is
53,016/59,175 text bytes, exactly the node object above the registry-slot-pool
checkpoint. Component resolution is out of line and contains checked integer
arithmetic plus no VM call, lock, atomic operation, or payload access.

Raw commands, variability, sizes, and assembly notes are in
[`benchmark-results/2026-08-25-node-pool-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-node-pool-wsl2-aarch64.txt).

## Next boundary

Production owner registration and final close now consume this node in
[owner-domain.md](owner-domain.md), and Phase 3 composes that domain with every
C40 slab class in [small-runtime.md](small-runtime.md). Phase 4's range-aware
thread abandonment and reaper now consume the same node components in
[abandoned-slab.md](abandoned-slab.md).
