# Cold-payload remote-return evidence

Date: 2026-08-25

Status: Phase 4 platform evidence complete on WSL2 AArch64; cache-to-cache
counters unavailable on this host

## Evidence boundary

This slice changes no allocator mechanism, metadata layout, memory order, or
policy. It adds an evidence probe and two protection tests around the existing
small-runtime lifecycle.

The tested class is C39: one 32-KiB object in an eight-page slab. The probe
warms the exact remote-route and owner-drain paths, writes one byte per payload
page, eagerly discards the complete slab, and then observes these operations
separately:

1. a peer routes the object to the external remote bitmap;
2. the owner acquire-drains that bitmap and reuses the exact address;
3. test code writes one byte per page as a measurement-sensitivity control.

Linux observations use `getrusage()` minor/major fault counts and `mincore()`
residency through the existing discard experiment model. Windows builds use
the model's process fault count and `QueryWorkingSetEx()` path; the current raw
measurement is Linux only. The probe is an experiment target, not allocator
code, and its mapping observation never enters a normal allocation path.

## Result

Ten optimized runs on 4-KiB-page WSL2 AArch64 were identical:

| Stage | Minor faults | Major faults | Resident pages before/after |
|---|---:|---:|---:|
| eager discard | n/a | n/a | 8 / 0 |
| remote free | 0 | 0 | 0 / 0 |
| owner drain and exact reuse | 0 | 0 | 0 / 0 |
| payload-write control | 8 | 0 | 0 / 8 |

The positive control matters: it demonstrates that this exact discarded range
does fault and become resident when payload is actually accessed. Therefore the
zero deltas for remote free and drain are not merely an insensitive residency
measurement. Exact address reuse also proves the owner consumed the remote bit
rather than silently allocating a replacement slab.

Two GoogleTests independently set the complete eight-page payload slab to
`NALLOC_VM_ACCESS_NONE`. Remote return plus owner drain/reuse succeeds under
that protection. Abandonment, a live reaper pass, final remote return, and
empty reaping also succeed before access is restored. An allocator payload
read or write in any covered operation would terminate the test process.
Protection toggling exists only in the test; the allocator does not call
`mprotect()` around normal operations.

## Cache-line counter boundary

The WSL2 AArch64 PMU exposes generic cycles, instructions, cache references,
cache misses, and L1D events. It exposes no HITM, snoop, ARM SPE, or equivalent
cache-to-cache ownership event. `perf c2c record` reports that no PMU supports
the required memory events. Whole-probe generic counters are recorded only to
show that PMU access works; they cannot distinguish a deliberately shared
remote line from the owner-local line and are not presented as invalidation
evidence.

The existing structure and assembly evidence therefore remain the applicable
guarantee on this host: local operations use ordinary owner-local records,
while remote free performs one release RMW on the separate 64-byte remote
record. HITM/cache-to-cache collection remains a portability measurement to
repeat on native hardware that exposes a suitable event, not a reason to invent
a proxy metric or hold the Phase 5 mechanism boundary open.

## Cost and verification

Production code and the core archive are unchanged. The evidence executable is
76,014 text bytes when statically linked with the complete core and discard
model; it is not installed or included without `NALLOC_BUILD_EXPERIMENTS`.
The development suite now contains 303 tests.

Raw environment, commands, observations, and PMU diagnostics are in
[`benchmark-results/2026-08-25-cold-payload-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-cold-payload-wsl2-aarch64.txt).

## Next boundary

Phase 4 is complete. The first Phase 5 composition of the external run-head,
descriptor span, returned-run, and owner-domain mechanisms is now complete in
[medium-runtime.md](medium-runtime.md) without changing the small paths.
Retained commitment state is its next VM-lifecycle boundary.
