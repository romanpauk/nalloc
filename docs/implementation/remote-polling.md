# Bounded remote polling for non-active slabs

Date: 2026-08-29

Status: implemented Phase 4 owner-side discovery; abandoned-owner reclamation
is implemented separately; active-exhaustion drain and immutable-span polling
are integrated into the Phase 7 preload transition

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

A normal refill requests the class's generated logical slab-page budget,
currently one through 32 pages. Immutable slab descriptors let the cursor skip
the known remainder of a canonical slab, so physical metadata inspections are
no greater than the requested budget and may be as low as one for a 32-page
slab. Cursor coverage is at least the requested budget and can exceed it by at
most 31 pages when the final inspection proves the remainder of a slab. This
makes cursor progress advance at least as quickly as heap growth without
inspecting every interior descriptor of a known span.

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

## Active exhaustion and immutable-span checkpoint

The Phase 7 preload transition now consumes remote returns from its exhausted
active slab before entering generic candidate/refill policy. The owner derives
the external local and remote records arithmetically from the already published
active anchor, checks at most four bitmap words, acquire-detaches pending words,
merges them into the owner-local bitmap, and consumes one returned slot. This
path is out of line and runs only after the complete local slot cache and bitmap
are exhausted. Public `malloc` and its common cached hit are unchanged.

The non-active cursor now asks the descriptor probe how many logical pages are
covered by the immutable slab whose descriptor it inspected. An interior page
advances to the end of that same validated slab; a canonical anchor advances by
the full slab size. Free, other-regime, unavailable, or unrecognised pages still
advance by one. Invalid metadata aborts before publishing the new owner-only
cursor. The maximum per-inspection logical advance is 32 pages and total
coverage is at most budget plus 31, so a 4,096-page arena and a 16-bit
accumulator remain bounded. Since the cursor starts below the arena span and
one advance is at most 32, one subtraction suffices to wrap the cursor.

Remote publication is unchanged: a writer performs one release OR in the
isolated remote word. The owner may first issue a relaxed zero hint load. A zero
seen while a writer races is only a missed opportunity; the remote word remains
authoritative for the next transition. A nonzero word is detached by acquire
exchange, which synchronizes with the release OR before the owner merges and
allocates the slot. A return racing after the exchange remains in the remote
word. Therefore neither race loses a return, and no owner-local hot line is
written by a remote thread.

The focused exhausted-active cycle falls from 93.9 ns through the generic
transition to 23.3 ns through direct drain-and-consume. The immutable-span
benchmark advances 32 logical pages across a densely packed chunk of 32-page
slabs in 140 ns median. More importantly, the exact separate-process 32-KiB,
batch-64 producer/consumer A/B falls from 252.264 to 129.754 ns/pair (-48.6%).
In a separate same-session allocator comparison the current nalloc median is
112.462 ns/pair versus 227.679 for jemalloc; this is one focused workload, not
an allocator-wide ranking.

The two production changes add 576 bytes to `libnalloc.so` `.text` over the
91,100-byte pre-change artifact, for 91,676 bytes total. Public `malloc` remains
468 bytes, public `free` remains 164 bytes, `.tbss` remains 472 bytes, and
`.bss` remains 1,160 bytes. They add no persistent metadata, TLS, payload
access, public-path atomic, lock, or OS operation.

The complete 403-test development suite, 402-test ASan+UBSan suite, and
402-test TSan suite pass. Dependency-aware clang-tidy, clang-format,
dependency-free GCC Release, MinGW Windows x64, and GCC/Clang AArch64 Release
assembly inspection also pass.

One alternative was measured and rejected: caching the last remote-free route
in the existing 24-byte TLS return lane. The descriptor-guarded cached route
measured about 10.7 ns versus about 8.0 ns for existing arithmetic routing and
grew `.text` by roughly 700 bytes. It was fully reverted; remote writers keep
the small deterministic descriptor route.

Raw environment, commands, hashes, samples, and the exact A/B are in
[`benchmark-results/2026-08-29-upper-small-remote-transition-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-upper-small-remote-transition-wsl2-aarch64.txt),
[`benchmark-results/2026-08-29-upper-small-span-poll-ab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-upper-small-span-poll-ab-wsl2-aarch64.txt)
and the current allocator matrix in
[`benchmark-results/2026-08-29-upper-small-span-poll-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-upper-small-span-poll-wsl2-aarch64.txt).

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

These numbers measured the former one-to-eight-page policy. The current wider
shape policy can pay the already-measured 32-page poll cost, but amortizes it
over up to four 32-KiB allocations instead of one. The one-page cost remains
amortized over 256 allocations for class 0. The alternating benchmark includes
remote routing/RMW, owner polling/drain, density selection, and exact
reallocation. The current capacity policy and focused end-to-end evidence are
in [small-shape-capacity.md](small-shape-capacity.md).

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
