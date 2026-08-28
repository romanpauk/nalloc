# Bounded remote polling for non-active slabs

Date: 2026-08-25

Status: implemented Phase 4 owner-side discovery; abandoned-owner reclamation
is implemented separately

## Decision and ownership

Remote free remains the descriptor-routed single release RMW described in
[small-slab-remote.md](small-slab-remote.md). No owner notification write,
queue, pointer, or new metadata plane was added. Instead, an owner whose inline
allocation missed polls external slab metadata on the refill path.

The owner alone advances a 12-bit round-robin cursor, acquire-drains remote
words, merges its local bitmaps, and updates complete candidate chains. The
cursor occupies previously unused high bits of the existing 64-bit active
policy word. A full-to-partial drain links the slab into its complete owner
candidate chain. The low C40 bits remain density-reorder flags, so the active
table stayed 328 bytes and complete thread state stayed 416 bytes at this
checkpoint; the later biased-reference entry layout grows them to 336 and 424
bytes respectively.

## Bounded policy

A normal refill polls exactly the requested class's generated slab-page count,
currently one through eight pages and structurally capped at 32. This makes
metadata inspection advance at least as quickly as heap growth: creation of one
replacement slab consumes the same number of payload pages.

When a replacement or existing partial slab becomes active, the cursor resets
to the previous active anchor. This deliberately watches the most recently
full slab first, covering producer/consumer handoff without growing a third
slab. Other older returns remain pending and safe while the cursor advances.

At the eight-chunk owner ceiling, a failed bounded attempt performs one complete
4,096-page metadata sweep before allocation reports unavailable. A return
already published anywhere in the owner arena is therefore considered before a
hard capacity failure. This pressure path is bounded but intentionally cold.

Polling reads descriptors and external bitmap records only. It never touches
payload, invokes the OS, waits, or changes another thread's owner-local line.
Successful drains preceding later corruption remain conservatively merged; the
domain is quarantined rather than attempting rollback.

## Why no notification atomic

An owner-wide class notification would add a second shared RMW to the first
remote return in a bitmap word and concentrate unrelated slabs on one owner
cache line. Exact notification would additionally require a queue or another
bitmap hierarchy. The measured polling policy covers the recent-old-slab case
in 349/368 ns with GCC/Clang while keeping remote free at its measured one-RMW
cost and adding no metadata. A notification mechanism remains an experiment if
real producer/consumer counters show this owner-side cost dominates.

The tradeoff is explicit: a return to an arbitrary older slab can remain
pending until the cursor reaches it, and a hard sweep costs about 34–36 us at
the 4,096-page ceiling. The allocator prefers this bounded owner cost over an
unconditional second remote-writer operation at this checkpoint.

## Verification and cost

Tests freeze cursor packing and invalid budgets, reuse a remotely returned
previous one-slot slab before creating a third, and fill all eight chunks before
proving that a hard sweep finds the oldest return. Existing concurrent bitmap
and integrated fan-in tests cover OR/exchange races. The complete 297-test
development, ASan+UBSan, and TSan suites pass, with clang-format,
dependency-aware clang-tidy, dependency-free Release, and MinGW Windows x64
cross-builds.

Seven-repetition optimized WSL2 AArch64 medians are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| no-pending poll, 1 page | 34.6 ns | 40.9 ns |
| no-pending poll, 8 pages | 95.4 ns | 103 ns |
| no-pending poll, 32 pages | 295 ns | 313 ns |
| no-pending hard sweep, 4,096 pages | 34.4 us | 35.8 us |
| remote return + alternating older-slab poll/reuse | 349 ns | 368 ns |

The one-page cost is amortized over 256 allocations for class 0; the eight-page
cost applies to the one-slot class. The alternating benchmark includes remote
routing/RMW, owner polling/drain, density selection, and exact reallocation.

The core archive grows from 67,048/75,329 to 68,016/76,245 text bytes with
GCC/Clang, a 968/916-byte increase. `small_slab_active.c` grows from 3,116/3,248 to
4,008/4,088 bytes and `small_runtime.c` from 3,572/4,912 to 3,648/4,988 bytes.
The local and remote fast paths are unchanged; AArch64 inspection still shows
one release atomic operation only on the remote branch.

Raw commands and variability are in
[`benchmark-results/2026-08-25-remote-polling-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-remote-polling-wsl2-aarch64.txt).

## Next boundary

External drain/empty classification is connected to stable-domain abandonment
and empty-only reclamation in [abandoned-slab.md](abandoned-slab.md).
[cold-payload.md](cold-payload.md) completes the available Phase 4 platform
evidence. The first explicit-context Phase 5 checkpoint is now recorded in
[medium-runtime.md](medium-runtime.md); external commitment state and
medium-aware abandoned reaping are complete in
[payload-state.md](payload-state.md) and
[abandoned-medium.md](abandoned-medium.md).
