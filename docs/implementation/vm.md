# Phase 2 injected VM backend

Date: 2026-08-24

Status: implemented production mechanism, including optional huge-page advice

## Contract

The VM package is an allocation-free C17 slow-path mechanism. Allocator code
receives a `nalloc_vm_backend` function table rather than calling platform APIs
directly. The table carries an opaque context for deterministic fakes and later
embedding; the default Linux/Windows backend is stateless. No VM call belongs
on the ordinary allocation or free path.

Regions use `uintptr_t base` plus `size_t bytes`. Integer addresses preserve the
core's checked unsigned arithmetic; conversion to an OS pointer occurs only at
the platform-call edge. `intptr_t` is not used because signed overflow is
undefined. All ranges are half-open and checked for zero and address overflow
before dispatch.

The lifecycle is:

```text
reserve   inaccessible address space, no eager payload commitment
commit    read/write access; physical pages remain demand-faulted
discard   committed/accessible but lazily reclaimable; contents may survive
decommit  inaccessible and eagerly discarded; recommit reads fresh zeroes
protect   committed range -> none, read-only, or read/write
advise    prefer/avoid huge backing without changing access or contents
release   remove the complete reservation and clear its region handle
```

A commit may cover a mixture of inaccessible reserved pages and already
committed pages. It makes the fresh pages accessible and zero without changing
the contents or accessibility of the committed subranges. This idempotent
whole-range contract lets a cold transaction batch mixed external descriptor
state into one payload VM call.

`retain` is intentionally no operation rather than a VM call. This keeps the
three physical states distinct: retained, lazy-reclaimable, and decommitted.
The mechanism exposes explicit status values for invalid input, unsupported
operations, address-space exhaustion, and other system errors. Policy decides
whether and when to discard or decommit.

## Platform implementations

Linux/POSIX reservation creates a larger `PROT_NONE` anonymous mapping, aligns
with checked `uintptr_t` arithmetic, and unmaps prefix/suffix slack. Linux adds
`MAP_NORESERVE` when available. Commit and protection use `mprotect`; this is a
page-pool slow path and never toggles metadata protection around malloc/free.
Linux lazy discard is `MADV_FREE`. Decommit first changes access to `PROT_NONE`,
then applies `MADV_DONTNEED`; advice failure restores read/write access.

Windows uses `MEM_RESERVE`, `MEM_COMMIT`, `MEM_RESET`, `MEM_DECOMMIT`,
`VirtualProtect`, and `MEM_RELEASE`. Aligned reservation uses a bounded
release/re-reserve retry because retaining an oversized reservation would
require hidden mapping state. A later Windows runtime gate may replace this
with `VirtualAlloc2` placeholders, without changing the injected interface.

The query reports native page size, Windows reservation granularity, lazy
discard support, huge-page information, and a separate advice capability.
Linux obtains the transparent huge-page PMD size from sysfs with a fixed stack
buffer and no allocation and implements prefer/avoid with `MADV_HUGEPAGE` and
`MADV_NOHUGEPAGE`. Windows uses `GetLargePageMinimum` for discovery but does
not advertise opportunistic advice. A zero huge-page size means unavailable,
not 2 MiB by assumption. The checked range helper selects only complete
huge-aligned pages inside a payload range without signed arithmetic. Allocator
eligibility policy is recorded in [huge-page.md](huge-page.md). NUMA hooks are
a later extension.

## Verification

The injected fake models four pages and rejects invalid transitions. Tests
cover wrapper validation without backend calls, complete-table validation,
commit/decommit/discard/protection transitions, injected operation failure,
and release-handle rollback. The real backend test reserves an aligned guarded
range, commits only its interior, writes it, exercises read-only/no-access
protection, lazily discards when supported, decommits/recommits, verifies fresh
zeroes, and releases the reservation.

All 74 project tests pass in the development build. The VM tests pass under
ASan+UBSan and TSan. clang-format, dependency-aware clang-tidy, a
dependency-free build, and MinGW Windows x64 cross-compilation pass.

## Benchmark and footprint

Seven-repetition WSL2 AArch64 release medians are:

| Operation | GCC 16.2 binary | Clang 22.1 binary |
|---|---:|---:|
| aligned 2-MiB reserve + release | 1.87 us | 3.32 us |
| one-page commit + decommit | 640 ns | 680 ns |
| one-page read-only/read-write round trip | 461 ns | 503 ns |
| one-page lazy discard | 197 ns | 206 ns |

These are OS mechanism costs, not compiler or allocator throughput claims.
Aligned reserve timing is especially sensitive to virtual-address layout and
whether one or two slack mappings must be removed. The results reinforce that
VM work must be batched and kept out of allocator fast paths.

The generic dispatch/validation object is 1,128 bytes with GCC and 1,416 bytes
with Clang. The Linux platform object is 1,511 and 1,691 bytes respectively,
including its 64-byte immutable function table. The complete production core
is 6,814 bytes with GCC and 7,141 bytes with Clang as reported by `size`.

Raw commands and results are in
[`benchmark-results/2026-08-24-production-vm-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-production-vm-wsl2-aarch64.txt).

## Next boundary

The guarded payload/metadata transaction is now complete and recorded in
[geometry-bootstrap.md](geometry-bootstrap.md). The page/run bitmap and its
hierarchical chunk directory are recorded in [page-bitmap.md](page-bitmap.md)
and [chunk-directory.md](chunk-directory.md). Their transactional backend
consumer is recorded in [page-pool.md](page-pool.md), which is now a locked
reference mechanism. Its first production lock-free claim leaf is recorded in
[chunk-claim.md](chunk-claim.md), and the lifecycle/owner word is recorded in
[chunk-lifecycle.md](chunk-lifecycle.md). Guarded state-plane mapping and the VM
failure transaction are recorded in [metadata-plane.md](metadata-plane.md).
`OWNED` chunks, external descriptor publication, and payload commitment now
compose through the owner-local page arena. The first conservative huge-page
policy advises only fully committed chunks and is recorded in
[huge-page.md](huge-page.md). Retention, lazy discard, decommit, sparse-hole
demotion, and memory-pressure policy remain separate policy-visible states.
