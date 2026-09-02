# Phase 5 generated extent-class claim mechanism

Date: 2026-08-25

Status: generated geometry, fixed-window partition/routing, guarded group pool,
arithmetic anchor mapping, and whole-extent atomic claim implemented; external
extent heads/descriptors, VM composition, and public dispatch remain

## Contract and boundary

This checkpoint implements the smallest independently useful extent-backing
mechanism. A generated immutable record maps a requested size and power-of-two
alignment to a chunk-rounded extent stride. A separately placed atomic group
claims one complete extent before later code commits payload or publishes
descriptors. It never reserves a multiword run piecemeal.

The mechanism accepts a compact extent class ID, first chunk ID, extent count, and
generated stride. It returns a 16-bit group-local extent ID and a 32-bit anchor
page ID. All address arithmetic stays unsigned; the checked initializer proves
that the final extent fits the 32-bit page-ID geometry before any shift or
multiplication. No payload address is dereferenced, and no allocator state or
pointer is stored in payload.

Initialization is exclusive. Claim and release may be concurrent. A successful
claim exclusively owns the complete extent but does not imply committed payload
or a live allocation. Release is legal only after later runtime code has
retired the external extent head and all page descriptors; its release RMW
publishes that retirement to the next acquire claim.

## Generated capacity geometry

The 4-KiB-page baseline contains 25 monotonically increasing usable capacities:

```text
256K, 384K, 512K, 768K,
1M, 1.5M, 2M, 3M,
4M, 6M, 8M, 12M, ... 1G
```

Each immutable record is eight bytes: a 32-bit usable page count, 16-bit stride
in 2-MiB chunks, and a reserved 16-bit zero. The complete table is 200 bytes.
Stride rounds capacity upward to complete chunks, so every slot begins on a
chunk boundary and virtual tail waste is less than one chunk. The extent bit
owns this complete virtual slot, but the future runtime will commit only the
native-page-rounded requested range. Unused class capacity and the chunk tail
remain uncommitted unless a later operation explicitly grows into them.
First-fit mapping additionally requires stride bytes to be divisible by the
requested alignment. Geometry bootstrap now aligns the 4-KiB payload window to
the 1-GiB maximum generated stride, while partition generation aligns every
extent class start to its own stride.

The fixed partition now gives each class an equal chunk budget within the final
one-eighth of each 4-KiB geometry profile, after stride alignment. A extent class may
compose multiple 256-extent groups; the largest generated span needs 164. See
[extent-partition.md](extent-partition.md) for the exact division, compact routing
record, non-4-KiB boundary, and ordinary-pool exclusion. The 1-GiB ceiling is
explicit; larger requests remain policy work rather than an implicit direct-map
escape hatch.

## Shared atomic-slot mechanism

Chunk claims and extent claims now call one C17 atomic-slot primitive
after domain-specific validation. Its mapped address is `base + slot * stride`,
allowing a chunk wrapper to tail-call the shared mechanism and an extent wrapper
to derive both the extent and anchor IDs. The primitive governs at most 256
slots:

| State | Bytes |
|---|---:|
| four authoritative `_Atomic uint64_t` leaves | 32 |
| advisory `_Atomic uint32_t` nonempty-word mask | 4 |
| domain geometry and compact IDs | 12 |
| monotonic searched summary | 4 |
| explicit padding | 12 |

The resulting extent-class group is one cache line. One means available. Claim
searches circularly from a hint and acquire-CAS clears one bit. Release performs
a release `fetch_or`; duplicate release is reported. Advisory summary mutation
is relaxed. A complete leaf fallback makes a releaser paused between leaf and
summary publication unable to hide capacity. Failed CAS means another claimant
made progress; there is no lock, spin on owner state, allocation, OS call, or
payload access.

The cache line is deliberately shared cold state. Independent groups scale,
while directing every thread to one group is expected to contend. Later extent class
selection must shard/group requests; it must not place this line in thread-local
hot state or pretend the adversarial shared-group cost is avoidable through
padding.

Both general and exact claim entry points relaxed-publish `searched = 1`
before attempting the authoritative availability claim. The bit is monotonic
for the pool lifetime and uses four bytes of the former padding, so the group
remains 64 bytes. It publishes no protected state: the availability leaves and
extent-head lifecycle retain their existing acquire/release ownership protocol.
A concurrent observer may temporarily miss a group whose first claim has not
yet made the relaxed store visible; the level-triggered retention coordinator
resamples and a false positive is permanently safe. The summary lets a cold
retention observation skip every extent head in groups that allocation has
never searched without adding a retirement write or an allocation/free-path
cache line.

## Verification and measured cost

Nine GoogleTests cover the exact table and line sizes, capacity and
chunk-tail bounds, independent 50,000-case size/alignment mapping,
1/63/64/65/255/256 extent boundaries, 50,000 randomized claim/release
operations against an independent model, exact anchor arithmetic, stalled
negative and positive summary publication, eight-thread unique claims and
cross-thread returns, page-ID overflow, alignment, exhaustion, duplicate
release, corrupt records, and unchanged failure outputs. The pre-existing
chunk claim tests exercise the same shared atomic protocol independently.

On WSL2 AArch64, seven-repetition Release medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| cycling sizes, 4-KiB-aligned map | 10.7 ns | 10.8 ns |
| claim + release | 12.8 ns | 14.0 ns |
| independent groups, 1 thread | 12.5 ns | 13.9 ns |
| independent groups, 2 threads | 13.1 ns | 14.2 ns |
| independent groups, 4 threads | 13.9 ns | 15.0 ns |
| independent groups, 8 threads | 15.1 ns | 16.6 ns |
| one shared group, 2 threads | 81.9 ns | 87.0 ns |
| one shared group, 4 threads | 304 ns | 339 ns |
| one shared group, 8 threads | 902 ns | 912 ns |

These timings contain claim and immediate release only, not descriptor work,
payload commit, page faults, or a public allocation call. Shared-group numbers
are an adversarial contention baseline. The reusable core, chunk wrapper, and
extent wrapper/table occupy 5,204 bytes of GCC object `.text` and 5,520 bytes
with Clang. Relative to the preceding checkpoint, the complete core archive
grows by 3,060 and 3,144 bytes respectively; part of the shared core replaces
the former standalone chunk algorithm.

Raw commands and measurements are in
[`benchmark-results/2026-08-25-extent-class-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-extent-class-wsl2-aarch64.txt).

## Materialized pool and next boundary

The [guarded extent pool](extent-pool.md) now materializes every generated group
in separately mapped metadata, with an immutable page-separated directory and
bounded cross-group selection. The next checkpoint adds a compact external
extent-head lifecycle, descriptor-last publication, payload commit rollback or
quarantine, arithmetic free routing, and protected-payload tests. Only complete
allocation/free lifecycle data and internal/virtual/RSS fragmentation can
choose the 256-KiB versus 1-MiB cutover.
